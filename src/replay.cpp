// `replay [-j JOBS] VECTORS OUT [NAME...]`: each translated function against its Redux vectors (vectors.bin from
#include "compiler.h"
// asm2c pack), one forked child per vector in JOBS shard processes; writes OUT/results.tsv and OUT/functions.tsv.
#include "functions.h"
#include "game.h"
#include "gte.h"
#include "memory.h"
#include "table.h"
#include "thread.h"
#include <algorithm>
#include <cinttypes>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>
#include <unordered_map>
#include <vector>

using namespace smt;

namespace {

constexpr u32 vectorMagic = 0x56544D53;    // "SMTV"
constexpr u32 vectorVersion = 1;
/// Vector flags, as `asm2c pack` writes them from the Redux capture.
enum VectorFlag : u32 {
    flagIo = 1,
    flagBios = 2,
    flagInterrupts = 4,
    flagSyscalls = 8,
    flagDriver = 16,
    flagIsr = 32,
    flagReduxPass = 64,
    flagReduxFail = 128,
};
/// Vectors with these flags depend on hardware or BIOS state the replay does not have; they run but are not judged.
constexpr u32 excludedFlags = flagIo | flagBios | flagInterrupts | flagSyscalls | flagDriver;
constexpr u32 registerCount = 34;    // r0-r31, lo, hi
constexpr u32 gteCount = 64;
constexpr u32 regA0 = 4, regV0 = 2, regSp = 29;
/// Argument words a call entry may read: up to 18 parameter words, or a variadic call's 16.
constexpr u32 argumentWords = 32;
constexpr u32 windowStart = 0x80117790;
constexpr u32 windowEnd = 0x80125360;
/// libetc's interrupt stack inside `_intr_env`: vblank and DMA callbacks run on it, below `startIntr_tbl`.
constexpr u32 interruptStackLow = 0x800AEEAC;
constexpr u32 interruptStackHigh = 0x800AFE84;
/// The scratchpad: the sites that switch sp to it save the main sp at its top, and the translation drops the switch.
constexpr u32 scratchpadStart = 0x1F800000;
constexpr u32 scratchpadEnd = 0x1F800400;
constexpr u32 linkMask = 0xFFFFFF;
constexpr u32 timeoutSeconds = 5;
constexpr u32 maxRetries = 64;
constexpr std::uintptr_t pageSize = 4096;
constexpr u8 poisonZero = 0x00;
constexpr u8 poisonOnes = 0xFF;

struct Chunk {
    u32 address, size;
    const u8 *bytes;
};

struct Vector {
    u32 ida, entry, overlayId, flags, run, call, stackLow;
    u32 in[registerCount], out[registerCount], gteIn[gteCount], gteOut[gteCount];
    std::vector<Chunk> reads, writes;
};

/// A PS1 address range and the host address its first byte maps to.
struct Range {
    u32 game, size, host;
};

/// The English patch's block, which lies in the Japanese game's heap; the vectors are Japanese runs.
bool isEnglishPatchBlock(const GameBlock &b) { return std::string_view(getName(b.name)) == "enpatch"; }

/// PS1 addresses to host addresses for one loaded overlay: the blocks, the window by the overlay,
/// and function starts to their host bodies.
struct AddressMap {
    std::vector<Range> ranges;
    s32 overlay;
    std::vector<Range> jumpTables;    // host 0: only the game range counts
    Range englishPatch{};             // its functions are no Japanese code

    explicit AddressMap(s32 overlay) : overlay(overlay) {
        u32 overlaySize = 0;
        const GameBlock *window = nullptr;
        for (u32 i = 0; i < smtTable_blockCount; i++) {
            const GameBlock &b = smtTable_blocks[i];
            if (isEnglishPatchBlock(b))
                englishPatch = {b.game, b.size, b.host};
            else if (b.overlay < 0 && b.game == windowStart)
                window = &b;
            else if (b.overlay < 0)
                ranges.push_back({b.game, b.size, b.host});
            else if (b.overlay == overlay) {
                overlaySize = std::min(b.size, windowEnd - windowStart);
                ranges.push_back({windowStart, overlaySize, b.host});
            }
        }
        if (window && overlaySize < window->size)
            ranges.push_back({windowStart + overlaySize, window->size - overlaySize, window->host + overlaySize});
        std::ranges::sort(ranges, {}, &Range::game);
        for (u32 i = 0; i < smtTable_jumpTableCount; i++) {
            const GameJumpTable &t = smtTable_jumpTables[i];
            if (t.overlay < 0 || t.overlay == overlay)
                jumpTables.push_back({t.game, t.size, 0});
        }
    }

    const Range *find(u32 address) const {
        auto it = std::ranges::upper_bound(ranges, address, {}, &Range::game);
        if (it == ranges.begin())
            return nullptr;
        --it;
        return address - it->game < it->size ? &*it : nullptr;
    }

    std::optional<u32> getHost(u32 address) const {
        const Range *r = find(address);
        if (!r)
            return std::nullopt;
        return r->host + (address - r->game);
    }

    /// A memory word as translated code holds it; jump table words stay PS1 code addresses.
    std::optional<u32> mapWord(u32 address, u32 value) const {
        for (const Range &t : jumpTables)
            if (address - t.game < t.size)
                return std::nullopt;
        return mapValue(value);
    }

    /// A packet tag as translated code holds it: the top byte kept, the low 24 bits a host link.
    std::optional<u32> mapLink(u32 value) const {
        auto host = getHost(0x80000000 | (value & linkMask));
        if (!host)
            return std::nullopt;
        return (value & ~linkMask) | (*host & linkMask);
    }

    /// A value as translated code holds it: a function start becomes its host body, a data address its host address.
    std::optional<u32> mapValue(u32 value) const {
        if (value - englishPatch.game >= englishPatch.size)
            if (u32 host = getFunctionIndex().getHost(value, overlay))
                return host;
        return getHost(value);
    }
};

/// Game address of a host address in a block, for messages.
u32 getGameAddress(std::uintptr_t host) {
    for (u32 i = 0; i < smtTable_blockCount; i++) {
        const GameBlock &b = smtTable_blocks[i];
        if (host - b.host < b.size)
            return b.game + static_cast<u32>(host - b.host);
    }
    return 0;
}

void failCall(const char *what) {
    std::perror(what);
    std::exit(2);
}

u32 takeWord(const u8 *&p) {
    u32 v;
    std::memcpy(&v, p, 4);
    p += 4;
    return v;
}

std::vector<Chunk> takeChunks(const u8 *&p, u32 count) {
    std::vector<Chunk> chunks(count);
    for (Chunk &c : chunks) {
        c.address = takeWord(p);
        c.size = takeWord(p);
        c.bytes = p;
        p += (c.size + 3) & ~3u;
    }
    return chunks;
}

/// A read through the RAM mirrors past 2 MiB reaches kernel RAM, which the port has not; the vector skips it.
bool isRamMirror(u32 address) { return (address & 0x1FFFFFFF) - 0x200000 < 0x600000; }

/// Mapped words left unmapped: indices [first, last), counted over the argument registers then the read-set words,
/// every word holding `value`, or the read-set word at game address `word`.
struct Skip {
    s32 first = 0, last = 0;
    std::optional<u32> value;
    std::optional<u32> word;
    bool contains(s32 i, u32 v, u32 address) const {
        if (word)
            return address == *word;
        return value ? v == *value : i >= first && i < last;
    }
};

/// The child's side: prepares memory, calls the function, compares. Every result goes out through the pipe on fd 2.
struct Child {
    const Vector &vector;
    const AddressMap &map;
    u32 call;    ///< host address of the function's integer entry (argument words in, v0 out)
    u32 flags;
    u8 poison;
    Skip skip;    ///< mapped words left as their PS1 values

    static void report(const char *format, ...) SMT_PRINTF(1, 2) {
        char text[512];
        va_list ap;
        va_start(ap, format);
        s32 n = std::vsnprintf(text, sizeof text, format, ap);
        va_end(ap);
        if (n > 0 && write(2, text, std::min<std::size_t>(static_cast<std::size_t>(n), sizeof text - 1)) < 0)
            _exit(4);
    }

    static void handleSignal(s32 sig, siginfo_t *info, void *) {
        auto address = reinterpret_cast<std::uintptr_t>(info->si_addr);
        if (sig == SIGALRM)
            report("timeout after %u s\n", timeoutSeconds);
        else if (sig == SIGABRT)
            report("abort\n");
        else if (u32 game = getGameAddress(address))
            report("%s at game %08X, outside the vector's pages\n", strsignal(sig), game);
        else
            report("%s at host %" PRIxPTR "\n", strsignal(sig), address);
        _exit(0);
    }

    void run(std::span<u8> section) {
        // Host bytes of every chunk byte, and the pages that hold them.
        std::uintptr_t first = (reinterpret_cast<std::uintptr_t>(section.data()) + pageSize - 1) & ~(pageSize - 1);
        std::uintptr_t last = (reinterpret_cast<std::uintptr_t>(section.data()) + section.size()) & ~(pageSize - 1);
        std::vector<u8> open((last - first) / pageSize);
        auto openRange = [&](std::uintptr_t at, std::size_t size) {
            for (std::uintptr_t p = at & ~(pageSize - 1); p < at + size; p += pageSize)
                if (p >= first && p < last)
                    open[(p - first) / pageSize] = 1;
        };
        for (const auto *list : {&vector.reads, &vector.writes})
            for (const Chunk &c : *list)
                for (u32 b = 0; b < c.size; b++) {
                    if (list == &vector.reads && isRamMirror(c.address))
                        break;
                    auto h = map.getHost(c.address + b);
                    if (!h) {
                        report("unmapped address %08X\n", c.address + b);
                        return;
                    }
                    openRange(*h, 1);
                }
        // The guest stack and the scratchpad are open whole: the function's frame lies below the entry sp.
        for (u32 i = 0; i < smtTable_blockCount; i++) {
            std::string_view name = getName(smtTable_blocks[i].name);
            if (name == "stack" || name == "scratchpad")
                openRange(smtTable_blocks[i].host, smtTable_blocks[i].size);
        }
        if (mprotect(reinterpret_cast<void *>(first), last - first, PROT_NONE))
            failCall("mprotect");
        for (std::size_t pg = 0; pg < open.size(); pg++)
            if (open[pg]) {
                void *at = reinterpret_cast<void *>(first + pg * pageSize);
                if (mprotect(at, pageSize, PROT_READ | PROT_WRITE))
                    failCall("mprotect");
                std::memset(at, poison, pageSize);
            }

        // The read set, with the words that hold PS1 addresses mapped.
        s32 mapped = 0;
        u32 args[4];
        for (u32 i = 0; i < 4; i++) {
            auto m = map.mapValue(vector.in[regA0 + i]);
            args[i] = m && !skip.contains(mapped++, vector.in[regA0 + i], 0) ? *m : vector.in[regA0 + i];
        }
        for (const Chunk &c : vector.reads) {
            if (isRamMirror(c.address))
                continue;
            for (u32 b = 0; b < c.size; b++)
                *reinterpret_cast<u8 *>(static_cast<std::uintptr_t>(*map.getHost(c.address + b))) = c.bytes[b];
            for (u32 b = (4 - (c.address & 3)) & 3; b + 4 <= c.size; b += 4) {
                u32 value;
                std::memcpy(&value, c.bytes + b, 4);
                auto m = map.mapWord(c.address + b, value);
                if (m && !skip.contains(mapped++, value, c.address + b))
                    std::memcpy(reinterpret_cast<void *>(static_cast<std::uintptr_t>(*map.getHost(c.address + b))), &*m, 4);
            }
        }

        // Expected memory: the open pages now, with the write set over them.
        std::vector<u8> want(open.size() * pageSize);
        for (std::size_t pg = 0; pg < open.size(); pg++)
            if (open[pg])
                std::memcpy(&want[pg * pageSize], reinterpret_cast<void *>(first + pg * pageSize), pageSize);
        std::unordered_map<std::uintptr_t, u32> alternate;    // host word -> expected value with a mapped address
        std::unordered_map<std::uintptr_t, u32> links;        // host word -> expected value as a packet tag
        auto getWantedByte = [&](std::uintptr_t host) -> u8 * {
            return host >= first && host < last ? &want[host - first] : nullptr;
        };
        for (const Chunk &c : vector.writes) {
            for (u32 b = 0; b < c.size; b++)
                if (u8 *w = getWantedByte(*map.getHost(c.address + b)))
                    *w = c.bytes[b];
            for (u32 b = (4 - (c.address & 3)) & 3; b + 4 <= c.size; b += 4) {
                u32 value;
                std::memcpy(&value, c.bytes + b, 4);
                if (auto m = map.mapWord(c.address + b, value))
                    alternate.emplace(*map.getHost(c.address + b), *m);
                if (auto m = map.mapLink(value))
                    links.emplace(*map.getHost(c.address + b), *m);
            }
        }
        // Writes below the entry sp in its region are the function's locals, not results; the capture knows the main
        // stack and the scratchpad; interrupt callbacks run on libetc's stack.
        u32 sp = vector.in[regSp];
        u32 stackLow = sp > interruptStackLow && sp <= interruptStackHigh ? interruptStackLow : vector.stackLow;
        auto spHost = map.getHost(sp), lowHost = map.getHost(stackLow);
        std::uintptr_t localsHigh = spHost.value_or(0), localsLow = lowHost && *lowHost <= localsHigh ? *lowHost : localsHigh;
        // The scratchpad holds no results: the translation drops the sp switch, so a function that runs a callee on it
        // leaves the host bytes of its own frame there instead.
        std::uintptr_t scratchLow = *map.getHost(scratchpadStart);
        std::uintptr_t scratchHigh = scratchLow + (scratchpadEnd - scratchpadStart);

        // The argument words: a0-a3, then the words the caller stored at sp + 16 (as the read set has them, mapped).
        u32 words[argumentWords] = {args[0], args[1], args[2], args[3]};
        for (u32 k = 4; k < argumentWords; k++)
            if (auto h = map.getHost(sp + 4 * k); h && *h >= first && *h + 4 <= last && open[(*h - first) / pageSize])
                std::memcpy(&words[k], reinterpret_cast<void *>(*h), 4);

        static u8 altstack[65536];
        stack_t ss{};
        ss.ss_sp = altstack;
        ss.ss_size = sizeof altstack;
        if (sigaltstack(&ss, nullptr))
            failCall("sigaltstack");
        struct sigaction sa{};
        sa.sa_sigaction = handleSignal;
        sa.sa_flags = SA_SIGINFO | SA_ONSTACK;
        for (s32 sig : {SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGALRM, SIGABRT})
            sigaction(sig, &sa, nullptr);
        std::copy(std::begin(vector.gteIn), std::end(vector.gteIn), getGte().registers.begin());
        alarm(timeoutSeconds);
        const GameEntry entry = reinterpret_cast<GameEntry>(static_cast<std::uintptr_t>(call));
        const u32 result = entry(words);
        alarm(0);

        // v0 is the result unless the prototype returns void; v1 is not a result.
        if ((flags & functionReturnsValue) && result != vector.out[regV0] &&
            result != map.mapValue(vector.out[regV0]).value_or(vector.out[regV0]) && result != map.mapLink(vector.out[regV0])) {
            report("v0 %08X, recorded %08X\n", result, vector.out[regV0]);
            return;
        }
        for (u32 r = 0; r < gteCount; r++)
            if (Gte::getHardwareBits(r, getGte().registers[r]) != Gte::getHardwareBits(r, vector.gteOut[r])) {
                report("gte register %u %08X, recorded %08X\n", r, getGte().registers[r], vector.gteOut[r]);
                return;
            }
        u32 diffs = 0;
        std::uintptr_t firstDiff = 0;
        std::string listed;    // the first differing bytes, as game address have/recorded
        for (std::size_t pg = 0; pg < open.size(); pg++) {
            if (!open[pg])
                continue;
            std::uintptr_t base = first + pg * pageSize;
            const u8 *have = reinterpret_cast<const u8 *>(base);
            if (!std::memcmp(have, &want[pg * pageSize], pageSize))
                continue;
            for (std::uintptr_t b = 0; b < pageSize; b++) {
                std::uintptr_t at = base + b;
                if (have[b] == want[pg * pageSize + b] || (at >= localsLow && at < localsHigh)
                    || (at >= scratchLow && at < scratchHigh))
                    continue;
                std::uintptr_t word = at & ~std::uintptr_t{3};
                auto alt = alternate.find(word);
                if (alt != alternate.end() && !std::memcmp(reinterpret_cast<const void *>(word), &alt->second, 4))
                    continue;
                auto link = links.find(word);
                if (link != links.end() && !std::memcmp(reinterpret_cast<const void *>(word), &link->second, 4))
                    continue;
                if (!diffs++)
                    firstDiff = at;
                if (diffs <= 6) {
                    char item[32];
                    std::snprintf(item, sizeof item, " %08X:%02X/%02X", getGameAddress(at), have[b], want[pg * pageSize + b]);
                    listed += item;
                }
            }
        }
        if (diffs) {
            report("%u bytes differ, first at %08X: %02X, recorded %02X;%s\n", diffs, getGameAddress(firstDiff),
                *reinterpret_cast<const u8 *>(firstDiff), *getWantedByte(firstDiff), listed.c_str());
            return;
        }
        report("ok\n");
    }

    /// Mapped-word retries: each mapped word alone (up to maxRetries), each read chunk with more than one
    /// mapped word, each mapped value held by more than one word.
    static std::vector<Skip> getSkips(const Vector &v, const AddressMap &map) {
        std::vector<Skip> skips, chunks;
        std::map<u32, u32> values;
        s32 n = 0;
        for (u32 i = 0; i < 4; i++)
            if (map.mapValue(v.in[regA0 + i])) {
                n++;
                values[v.in[regA0 + i]]++;
            }
        for (const Chunk &c : v.reads) {
            if (isRamMirror(c.address))
                continue;
            s32 first = n;
            for (u32 b = (4 - (c.address & 3)) & 3; b + 4 <= c.size; b += 4) {
                u32 value;
                std::memcpy(&value, c.bytes + b, 4);
                if (map.mapWord(c.address + b, value)) {
                    n++;
                    values[value]++;
                }
            }
            if (n - first > 1)
                chunks.push_back({first, n, {}, {}});
        }
        for (s32 i = 0; i < std::min<s32>(n, maxRetries); i++)
            skips.push_back({i, i + 1, {}, {}});
        skips.insert(skips.end(), chunks.begin(), chunks.end());
        for (const auto &[value, count] : values)
            if (count > 1)
                skips.push_back({0, 0, value, {}});
        return skips;
    }
};

/// Runs one vector in a forked child; returns the child's last line ("ok" when it passed).
std::string runVector(const Vector &v, const AddressMap &map, const GameFunction &f, std::span<u8> section, u8 poison, Skip skip) {
    s32 fds[2];
    if (pipe(fds))
        failCall("pipe");
    std::fflush(stdout);
    std::fflush(stderr);
    pid_t pid = fork();
    if (pid < 0)
        failCall("fork");
    if (pid == 0) {
        close(fds[0]);
        dup2(fds[1], 2);
        Child child{v, map, f.call, f.flags, poison, skip};
        child.run(section);
        _exit(0);
    }
    close(fds[1]);
    std::string text;
    char buffer[1024];
    for (ssize_t n; (n = read(fds[0], buffer, sizeof buffer)) > 0;)
        text.append(buffer, static_cast<std::size_t>(n));
    close(fds[0]);
    s32 status;
    waitpid(pid, &status, 0);
    while (!text.empty() && text.back() == '\n')
        text.pop_back();
    std::ranges::replace(text, '\n', ' ');
    std::ranges::replace(text, '\t', ' ');
    if (text.empty())
        text = "child ended with status " + std::to_string(status) + " and no result";
    return text;
}

/// The class of a failure message, for the summary.
std::string classify(const std::string &message) {
    if (auto at = message.find("smtMissingCall: "); at != std::string::npos)
        return "native not written: " + message.substr(at + 26, message.find(' ', at + 26) - at - 26);
    if (message.contains("smtMissingCall: "))
        return "untranslated function";
    for (const char *prefix : {"unmapped address", "unmapped sp", "v0 ", "v1 ", "gte register", "timeout", "a2cCheckFunc", "a2cBadJump", "a2cBreak"})
        if (message.starts_with(prefix) || message.contains(std::string(prefix) + ":"))
            return prefix;
    if (message.contains("bytes differ"))
        return "memory differs";
    if (message.contains("outside the vector's pages"))
        return "access outside the vector's pages";
    if (message.contains("Segmentation fault"))
        return "host segfault";
    return message.substr(0, 40);
}

struct ReplayConfig {
    const char *vectors;
    std::string output;
    std::vector<std::string> names;
    u32 jobs = 1;
};

struct FunctionResult {
    u32 vectors = 0, excluded = 0, passed = 0, failed = 0, mapOnly = 0;
    bool replaced = false, exact = false;
    std::map<std::string, u32> classes;
};

/// Counts for one group of functions: translated ones, replaced ones without a body, or exact natives.
struct Tally {
    u32 vectors = 0, judged = 0, passed = 0, mapOnly = 0, functions = 0, functionsJudged = 0, functionsPassing = 0;
    std::map<std::string, u32> classes;

    void print(const char *group) const {
        std::printf("replay, %s: %u functions with %u vectors; %u judged (no io, BIOS, interrupt, syscall or driver flag), "
                    "%u pass, %u fail (%u only through the address map); %u functions with judged vectors, %u pass all of "
                    "them\n", group, functions, vectors, judged, passed, judged - passed, mapOnly,
            functionsJudged, functionsPassing);
        for (const auto &[kind, n] : classes)
            std::printf("  %s: %u\n", kind.c_str(), n);
    }
};

/// One row of results.tsv.
struct Row {
    std::string name, status, kind;
    u32 ida;
};

std::vector<std::string> splitTabs(const std::string &line) {
    std::vector<std::string> fields;
    for (std::size_t at = 0;;) {
        std::size_t tab = line.find('\t', at);
        fields.push_back(line.substr(at, tab - at));
        if (tab == std::string::npos)
            return fields;
        at = tab + 1;
    }
}

struct Runner {
    const ReplayConfig &config;
    std::span<u8> section;
    std::map<s32, AddressMap> maps;
    std::unordered_map<u32, const GameFunction *> byIda;
    std::vector<Vector> vectors;
    std::vector<u8> data;

    const AddressMap &getMap(u32 overlayId) {
        s32 overlay = -1;
        for (s32 i = 0; i < 8; i++)
            if (smtTable_overlayIds[i] == overlayId)
                overlay = i;
        return maps.try_emplace(overlay, overlay).first->second;
    }

    std::string getShardPath(u32 shard) const { return config.output + "/results." + std::to_string(shard) + ".tsv"; }

    /// Reads vectors.bin, keeping the vectors of known (and, when names are given, listed) functions.
    bool load() {
        FILE *file = std::fopen(config.vectors, "rb");
        if (!file)
            failCall(config.vectors);
        char buffer[1 << 16];
        for (std::size_t n; (n = std::fread(buffer, 1, sizeof buffer, file)) > 0;)
            data.insert(data.end(), buffer, buffer + n);
        std::fclose(file);
        const u8 *p = data.data(), *end = p + data.size();
        if (data.size() < 8 || takeWord(p) != vectorMagic || takeWord(p) != vectorVersion) {
            std::fprintf(stderr, "%s: %s is no vectors file\n", __func__, config.vectors);
            return false;
        }
        for (u32 i = 0; i < smtTable_functionCount; i++)
            byIda.emplace(smtTable_functions[i].ida, &smtTable_functions[i]);
        while (p < end) {
            Vector v{};
            v.ida = takeWord(p);
            v.entry = takeWord(p);
            v.overlayId = takeWord(p);
            v.flags = takeWord(p);
            v.run = takeWord(p);
            v.call = takeWord(p);
            v.stackLow = takeWord(p);
            for (u32 &r : v.in) r = takeWord(p);
            for (u32 &r : v.out) r = takeWord(p);
            for (u32 &r : v.gteIn) r = takeWord(p);
            for (u32 &r : v.gteOut) r = takeWord(p);
            u32 nreads = takeWord(p), nwrites = takeWord(p);
            v.reads = takeChunks(p, nreads);
            v.writes = takeChunks(p, nwrites);
            auto it = byIda.find(v.ida);
            if (it == byIda.end())
                continue;
            if (!config.names.empty() && std::ranges::find(config.names, getName(it->second->name)) == config.names.end())
                continue;
            vectors.push_back(std::move(v));
        }
        return true;
    }

    /// Runs every jobs-th vector from `shard` on, writing their rows to the shard's file.
    void runShard(u32 shard) {
        FILE *results = std::fopen(getShardPath(shard).c_str(), "w");
        if (!results)
            failCall("results shard");
        for (std::size_t i = shard; i < vectors.size(); i += config.jobs) {
            const Vector &v = vectors[i];
            const GameFunction &f = *byIda.at(v.ida);
            const AddressMap &map = getMap(v.overlayId);
            std::string message = runVector(v, map, f, section, poisonZero, {});
            if (message == "ok")
                message = runVector(v, map, f, section, poisonOnes, {});
            bool ok = message == "ok", excluded = (v.flags & excludedFlags) != 0, viaMap = false;
            std::string kind = ok ? "ok" : classify(message);
            // A failure that passes with one mapped word, or the mapped words of one read chunk, left
            // as their PS1 values.
            if (!ok && (kind == "memory differs" || kind == "v0 " || kind == "v1 " || kind == "access outside the vector's pages"
                           || kind == "host segfault" || kind == "a2cCheckFunc" || kind == "a2cBadJump"
                           || kind == "gte register")) {
                std::vector<Skip> skips = Child::getSkips(v, map);
                // A read word past maxRetries can still be the one that differs: try it first.
                u32 differs = 0;
                if (std::sscanf(message.c_str(), "%*u bytes differ, first at %x", &differs) == 1)
                    skips.insert(skips.begin(), Skip{0, 0, {}, differs & ~3u});
                for (std::size_t i = 0; i < skips.size() && !viaMap; i++) {
                    std::string retry = runVector(v, map, f, section, poisonZero, skips[i]);
                    if (retry == "ok")
                        retry = runVector(v, map, f, section, poisonOnes, skips[i]);
                    viaMap = retry == "ok";
                }
                if (viaMap)
                    kind = "address map false positive";
            }
            std::fprintf(results, "%s\t%08x\t%u\t%u\t%u\t%s\t%s\t%s\n", getName(f.name), v.ida, v.run, v.call, v.flags,
                excluded ? (ok ? "excluded-ok" : "excluded-fail") : ok ? "ok" : "fail", kind.c_str(), message.c_str());
            std::fflush(results);
        }
        std::fclose(results);
    }

    /// Joins the shard files into results.tsv and returns their rows.
    std::vector<Row> joinShards() {
        FILE *results = std::fopen((config.output + "/results.tsv").c_str(), "w");
        if (!results)
            failCall("results.tsv");
        std::fprintf(results, "function\tida\trun\tcall\tflags\tstatus\tclass\tmessage\n");
        std::vector<Row> rows;
        for (u32 shard = 0; shard < config.jobs; shard++) {
            std::string path = getShardPath(shard);
            FILE *in = std::fopen(path.c_str(), "r");
            if (!in)
                failCall(path.c_str());
            char *line = nullptr;
            std::size_t capacity = 0;
            for (ssize_t n; (n = getline(&line, &capacity, in)) > 0;) {
                std::fputs(line, results);
                std::vector<std::string> f = splitTabs(std::string(line, static_cast<std::size_t>(n - 1)));
                rows.push_back({f[0], f[5], f[6], static_cast<u32>(std::stoul(f[1], nullptr, 16))});
            }
            std::free(line);
            std::fclose(in);
            std::remove(path.c_str());
        }
        std::fclose(results);
        return rows;
    }

    s32 summarize(const std::vector<Row> &rows) {
        std::map<std::string, FunctionResult> functions;
        Tally translated, replaced, exact;
        auto getTally = [&](const FunctionResult &fr) -> Tally & { return fr.exact ? exact : fr.replaced ? replaced : translated; };
        for (const Row &row : rows) {
            FunctionResult &fr = functions[row.name];
            fr.replaced = (byIda.at(row.ida)->flags & functionReplaced) != 0;
            fr.exact = (byIda.at(row.ida)->flags & functionExact) != 0;
            Tally &t = getTally(fr);
            fr.vectors++;
            t.vectors++;
            if (row.status.starts_with("excluded")) {
                fr.excluded++;
                continue;
            }
            t.judged++;
            if (row.status == "ok") {
                fr.passed++;
                t.passed++;
                continue;
            }
            bool viaMap = row.kind == "address map false positive";
            fr.failed++;
            fr.classes[row.kind]++;
            t.classes[row.kind]++;
            t.mapOnly += viaMap;
            fr.mapOnly += viaMap;
        }
        FILE *summary = std::fopen((config.output + "/functions.tsv").c_str(), "w");
        if (!summary)
            failCall("functions.tsv");
        std::fprintf(summary, "function\tkind\tvectors\texcluded\tpassed\tfailed\tmap_only\tclasses\n");
        for (const auto &[name, fr] : functions) {
            std::string list;
            for (const auto &[kind, n] : fr.classes)
                list += (list.empty() ? "" : "; ") + kind + " " + std::to_string(n);
            std::fprintf(summary, "%s\t%s\t%u\t%u\t%u\t%u\t%u\t%s\n", name.c_str(), fr.exact ? "exact" : fr.replaced ? "replaced" : "translated",
                fr.vectors, fr.excluded, fr.passed, fr.failed, fr.mapOnly, list.c_str());
            Tally &t = getTally(fr);
            t.functions++;
            if (fr.passed + fr.failed > 0) {
                t.functionsJudged++;
                t.functionsPassing += fr.failed == 0;
            }
        }
        std::fclose(summary);
        translated.print("translated");
        replaced.print("replaced without a body");
        exact.print("exact natives");
        // The S3 and S5 check: every judged vector of a translated function or an exact native passes, but for address
        // map failures.
        for (const Tally *t : {&translated, &exact})
            if (t->judged != t->passed + t->mapOnly)
                return 1;
        return 0;
    }

    s32 run() {
        if (!load())
            return 2;
        std::fflush(stdout);
        std::vector<pid_t> shards;
        for (u32 shard = 0; shard < config.jobs; shard++) {
            pid_t pid = fork();
            if (pid < 0)
                failCall("fork");
            if (pid == 0) {
                runShard(shard);
                _exit(0);
            }
            shards.push_back(pid);
        }
        for (pid_t pid : shards) {
            s32 status;
            waitpid(pid, &status, 0);
            if (!WIFEXITED(status) || WEXITSTATUS(status)) {
                std::fprintf(stderr, "%s: shard ended with status %d\n", __func__, status);
                return 2;
            }
        }
        return summarize(joinShards());
    }
};

}

int main(int argc, char **argv) {
    ReplayConfig config{};
    s32 at = 1;
    if (at + 1 < argc && !std::strcmp(argv[at], "-j")) {
        config.jobs = std::max(1, std::atoi(argv[at + 1]));
        at += 2;
    }
    if (argc - at < 2) {
        std::fprintf(stderr, "usage: replay [-j JOBS] VECTORS OUT [NAME...]\n");
        return 2;
    }
    config.vectors = argv[at];
    config.output = argv[at + 1];
    config.names.assign(argv + at + 2, argv + argc);
    if (const std::string problem = fillGameData(SMT_DISC_DIR, false); !problem.empty()) {
        std::fprintf(stderr, "%s\n", problem.c_str());
        return 1;
    }
    Memory memory;
    Runner runner{config, memory.getSection(), {}, {}, {}, {}};
    // Translated frames whose address escapes live on the stack and need 32-bit addresses; forked children keep it.
    s32 status = 0;
    GameThread thread([&] { status = runner.run(); });
    thread.join();
    return status;
}
