// The access check build (SMT_CHECK_ACCESS): translated code's memory accesses outside its own frame come here
// (include/a2c.h A2C_MEM_CHECKED). Accesses the port cannot reproduce as the PS1 does are logged once per pc and kind;
// one outside game memory gets a zeroed scratch word instead.
#include "log.h"
#include "memory.h"
#include "table.h"
#include <algorithm>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <pthread.h>
#include <sys/mman.h>
#include <unordered_set>
#include <vector>

using namespace smt;

extern "C" char __executable_start[], _end[];    // the executable's image (ELF linker symbols)

namespace {
enum class AccessKind : u8 { unmapped, null, host, gap, blockEnd, crossBlock, stack, crossFrame };

const char *getKindName(AccessKind kind) {
    switch (kind) {
    case AccessKind::unmapped: return "unmapped";
    case AccessKind::null: return "null";
    case AccessKind::host: return "host";
    case AccessKind::gap: return "gap";
    case AccessKind::blockEnd: return "block-end";
    case AccessKind::crossBlock: return "cross-block";
    case AccessKind::stack: return "stack";
    case AccessKind::crossFrame: return "cross-frame";
    }
    return "?";
}

struct HostBlock {
    u32 host, size, game;
    s32 overlay;
    const char *name;
};

/// Shared by all game threads; filled once.
struct AccessState {
    std::once_flag init;
    u32 sectionStart = 0, sectionEnd = 0;
    std::vector<HostBlock> blocks;      ///< by host address
    u8 *scratch = nullptr;              ///< one page below 4 GiB
    std::mutex logLock;
    std::unordered_set<u64> logged;     ///< pc << 8 | kind
};

constexpr u32 maxFrames = 4096;

/// The frame arrays of the running translated functions on one thread, outermost (highest address) first.
struct FrameStack {
    u32 low[maxFrames];
    u32 high[maxFrames];
    u32 count = 0;
    u32 stackLow = 0, stackHigh = 0;    ///< the thread's stack
};

AccessState state;
SMT_THREAD_LOCAL FrameStack frames;

void initState() {
    const std::span<u8> section = getGameSection();
    state.sectionStart = static_cast<u32>(reinterpret_cast<std::uintptr_t>(section.data()));
    state.sectionEnd = state.sectionStart + static_cast<u32>(section.size());
    for (u32 i = 0; i < smtTable_blockCount; i++) {
        const GameBlock &b = smtTable_blocks[i];
        state.blocks.push_back({b.host, b.size, b.game, b.overlay, getName(b.name)});
    }
    std::sort(state.blocks.begin(), state.blocks.end(), [](const HostBlock &a, const HostBlock &b) { return a.host < b.host; });
    void *page = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    if (page == MAP_FAILED) {
        logError("%s: mmap: %s", __func__, std::strerror(errno));
        std::abort();
    }
    state.scratch = static_cast<u8 *>(page);
}

void initThread() {
    pthread_attr_t attr;
    void *base = nullptr;
    std::size_t size = 0;
    if (pthread_getattr_np(pthread_self(), &attr) == 0) {
        pthread_attr_getstack(&attr, &base, &size);
        pthread_attr_destroy(&attr);
    }
    frames.stackLow = static_cast<u32>(reinterpret_cast<std::uintptr_t>(base));
    frames.stackHigh = frames.stackLow + static_cast<u32>(size);
}

const HostBlock *findBlock(u32 address) {
    auto it = std::upper_bound(state.blocks.begin(), state.blocks.end(), address,
                               [](u32 a, const HostBlock &b) { return a < b.host; });
    if (it == state.blocks.begin())
        return nullptr;
    --it;
    return address - it->host < it->size ? &*it : nullptr;
}

/// True when block b follows a in both host and PS1 memory, so reading across the end gives the PS1 bytes.
bool isContiguous(const HostBlock *a, const HostBlock *b) {
    return a->host + a->size == b->host && a->game + a->size == b->game && a->overlay == b->overlay;
}

/// True when the host range from block a up to block b is one run of contiguous blocks.
bool isRun(const HostBlock *a, const HostBlock *b) {
    if (a > b)
        std::swap(a, b);
    for (const HostBlock *p = a; p < b; p++)
        if (!isContiguous(p, p + 1))
            return false;
    return true;
}

/// Index of the registered frame holding address, or -1.
s32 findFrame(u32 address) {
    for (s32 i = static_cast<s32>(frames.count) - 1; i >= 0; i--)
        if (address >= frames.low[i] && address < frames.high[i])
            return i;
    return -1;
}

void logAccess(AccessKind kind, u32 base, s32 disp, u32 size, u32 pc, bool write) {
    const u32 address = base + static_cast<u32>(disp);
    {
        std::lock_guard lock(state.logLock);
        if (!state.logged.insert(static_cast<u64>(pc) << 8 | static_cast<u8>(kind)).second)
            return;
    }
    // The PS1 address where the access lands in a block, else the frame offset or the host address.
    char where[64];
    const s32 frame = findFrame(address);
    if (const HostBlock *b = findBlock(address))
        std::snprintf(where, sizeof where, "%s+%X game %08X", b->name, address - b->host, b->game + address - b->host);
    else if (frame >= 0)
        std::snprintf(where, sizeof where, "frame %d of %u +%X", frame, frames.count, address - frames.low[frame]);
    else
        std::snprintf(where, sizeof where, "host %08X", address);
    logWarning("%s: %s %c pc %08X size %u base %08X disp %d at %s", __func__, getKindName(kind), write ? 'w' : 'r', pc,
               size, base, disp, where);
}

AccessKind classifySection(u32 base, u32 address, u32 size, bool &ok) {
    ok = false;
    const HostBlock *to = findBlock(address);
    if (!to)
        return AccessKind::gap;
    const u32 last = address + size - 1;
    if (last - to->host >= to->size) {
        const HostBlock *next = findBlock(last);
        if (!next || !isContiguous(to, next))
            return AccessKind::blockEnd;
    }
    if (base - state.sectionStart < state.sectionEnd - state.sectionStart) {
        const HostBlock *from = findBlock(base);
        if (from && from != to && !isRun(from, to))
            return AccessKind::crossBlock;
    }
    ok = true;
    return AccessKind::gap;
}

AccessKind classifyStack(u32 base, u32 address, u32 size, bool &ok) {
    ok = false;
    const s32 frame = findFrame(address);
    if (frame < 0 || address + size > frames.high[frame])
        return AccessKind::stack;
    const s32 baseFrame = findFrame(base);
    if (baseFrame >= 0 && baseFrame != frame)
        return AccessKind::crossFrame;
    ok = true;
    return AccessKind::stack;
}
}

extern "C" u32 a2cCheckAccess(u32 base, s32 disp, u32 size, u32 pc, u32 write) {
    std::call_once(state.init, initState);
    if (!frames.stackHigh)
        initThread();
    const u32 address = base + static_cast<u32>(disp);
    bool ok = false;
    AccessKind kind;
    if (address - state.sectionStart < state.sectionEnd - state.sectionStart) {
        kind = classifySection(base, address, size, ok);
        if (ok)
            return address;
        logAccess(kind, base, disp, size, pc, write);
        return address;
    }
    if (address - frames.stackLow < frames.stackHigh - frames.stackLow) {
        kind = classifyStack(base, address, size, ok);
        if (!ok)
            logAccess(kind, base, disp, size, pc, write);
        return address;
    }
    // Native data outside smt_data that native code hands to game code (argument words of a native call).
    const std::uintptr_t image = reinterpret_cast<std::uintptr_t>(__executable_start);
    if (address - image < reinterpret_cast<std::uintptr_t>(_end) - image) {
        logAccess(AccessKind::host, base, disp, size, pc, write);
        return address;
    }
    logAccess(address < 0x10000 ? AccessKind::null : AccessKind::unmapped, base, disp, size, pc, write);
    if (!write)
        std::memset(state.scratch, 0, 8);
    return static_cast<u32>(reinterpret_cast<std::uintptr_t>(state.scratch));
}

extern "C" u32 a2cEnterFrame(u32 frame, u32 size) {
    while (frames.count && frames.low[frames.count - 1] <= frame)
        frames.count--;
    if (frames.count == maxFrames) {
        logError("%s: more than %u frames", __func__, maxFrames);
        std::abort();
    }
    frames.low[frames.count] = frame;
    frames.high[frames.count] = frame + size;
    frames.count++;
    return frame;
}

extern "C" void a2cLeaveFrame(u32 *frame) {
    while (frames.count && frames.low[frames.count - 1] <= *frame)
        frames.count--;
}
