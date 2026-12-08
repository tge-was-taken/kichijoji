#include "crash.h"
#include "compiler.h"
#include "config.h"
#include "functions.h"
#include "game.h"
#include "log.h"
#include "memory.h"
#include "scrub.h"
#include "table.h"
#include "update.h"
#include "version.h"
#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <exception>
#include <format>
#include <string>
#include <string_view>
#include <thread>
#include <vector>
#ifdef _WIN32
#include <windows.h>
#include <dbghelp.h>
#include <tlhelp32.h>
#include <fcntl.h>
#include <io.h>
#else
#include <cxxabi.h>
#include <dirent.h>
#include <dlfcn.h>
#include <execinfo.h>
#include <spawn.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <ucontext.h>
#include <unistd.h>
#endif

extern "C" smt::u32 smtTable_getStateAddress(smt::u32 which);
extern "C" SMT_BAD_READ_NORETURN void a2cBadRead(smt::u32 address, smt::u32 pc);
#ifndef _WIN32
extern "C" char _GLOBAL_OFFSET_TABLE_[];
extern char **environ;
#endif

namespace smt {
namespace {
constexpr u32 reportSize = 1 << 17, maxFrames = 64, maxInfo = 24;
/// A game pointer below this is null plus an offset: on the PS1 the access reaches kernel RAM, which the port has not.
constexpr std::uintptr_t nullPageEnd = 0x10000;

void describeNullAccess(char *kind, std::size_t size, std::uintptr_t address) {
    std::snprintf(kind, size, "null pointer access at %08X (PS1 kernel RAM, a game bug with no fix yet)",
        static_cast<u32>(address));
}

/// True for an address in the page after game memory, which only a game access past its end reaches.
bool isGuardAccess(std::uintptr_t address) {
    const std::span<u8> guard = getGuardPage();
    return !guard.empty() && address - reinterpret_cast<std::uintptr_t>(guard.data()) < guard.size();
}

void describeGuardAccess(char *kind, std::size_t size, std::uintptr_t address) {
    std::snprintf(kind, size, "access past the end of game memory at %08X (a game overrun)", static_cast<u32>(address));
}

struct InfoLine {
    char key[24];
    char value[200];
};

char report[reportSize];
u32 reportLength = 0;
InfoLine info[maxInfo];
std::atomic<u32> infoCount{0};
char logFolder[512];
#ifndef _WIN32
char exePath[512];
#endif
bool playerRun = false;  ///< a window and no driver script: dialogs, which a driver run must not wait on
std::atomic<s32> crashingThread{0};
bool faultInReport = false;  ///< --crash=reportfault: the report faults part way
u64 (*vblankCount)(void *) = nullptr;
void *vblankContext = nullptr;
char reportPath[600];
char whereText[256];
char causeText[300];
bool reportHeaded = false;  ///< report holds the header and the sections written so far
#ifndef _WIN32
char signalStack[1 << 16];
#endif

#ifdef _WIN32
using FaultContext = EXCEPTION_POINTERS;
LPTOP_LEVEL_EXCEPTION_FILTER previousFilter = nullptr;
#else
struct FaultContext {
    s32 number;
    siginfo_t *details;
    void *context;
};
constexpr s32 fatalSignals[] = {SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT};
struct sigaction previousActions[std::size(fatalSignals)];
bool havePrevious = false;
#endif
void (*uploadCrash)(const char *cause) = nullptr;
void (*showStartupError)(const std::string &title, const std::string &text) = nullptr;

constexpr u32 maxThreads = 48, threadFrames = 32;

struct ThreadDump {
    s32 id;
    char name[32];
    std::uintptr_t frames[threadFrames];
    s32 count;
};
ThreadDump threadDumps[maxThreads];
u32 threadCount = 0;
std::atomic<s32> gameThreadId{0};
std::thread watchThread;
std::atomic<bool> watchStop{false};
std::atomic<u32> watchHolds{0};

void add(const char *format, ...) SMT_PRINTF(1, 2);
void add(const char *format, ...) {
    if (reportLength + 1 >= reportSize)
        return;
    va_list args;
    va_start(args, format);
    const s32 count = std::vsnprintf(report + reportLength, reportSize - reportLength, format, args);
    va_end(args);
    if (count > 0)
        reportLength = std::min<u32>(reportLength + static_cast<u32>(count), reportSize - 1);
}

void writeFile(const char *path, const char *text, u32 length, bool append) {
#ifdef _WIN32
    const s32 fd = _open(path, _O_WRONLY | _O_CREAT | (append ? _O_APPEND : _O_TRUNC) | _O_BINARY, 0600);
    if (fd >= 0) {
        if (_write(fd, text, length) < 0) {}
        _close(fd);
    }
#else
    const s32 fd = open(path, O_WRONLY | O_CREAT | (append ? O_APPEND : O_TRUNC), 0600);
    if (fd >= 0) {
        if (write(fd, text, length) < 0) {}
        close(fd);
    }
#endif
}

constexpr u32 frameTextSize = 400;
char frameText[maxFrames][frameTextSize];

/// The table entry of the game function named `name` (up to a space or a parenthesis), null when there is none.
const GameFunction *findGameFunction(const char *name) {
    std::size_t length = 0;
    while (name[length] && name[length] != ' ' && name[length] != '(' && name[length] != '+')
        ++length;
    for (u32 i = 0; i < smtTable_functionCount; ++i) {
        const char *entry = getName(smtTable_functions[i].name);
        if (std::strncmp(entry, name, length) == 0 && !entry[length])
            return &smtTable_functions[i];
    }
    return nullptr;
}

#ifndef _WIN32
/// Names the frames with addr2line (the debug info and symbol table, local functions too), dladdr when it is missing.
void symbolize(const std::uintptr_t *frames, s32 count) {
    for (s32 i = 0; i < count; ++i)
        frameText[i][0] = 0;
    char command[1800];
    s32 length = std::snprintf(command, sizeof command, "timeout 5 addr2line -f -C -p -e '%s'", exePath);
    for (s32 i = 0; i < count; ++i)
        length += std::snprintf(command + length, sizeof command - length, " 0x%lx", frames[i]);
    if (std::FILE *pipe = popen(command, "r")) {
        for (s32 i = 0; i < count && std::fgets(frameText[i], frameTextSize, pipe); ++i) {
            const std::size_t end = std::strcspn(frameText[i], "\n");
            frameText[i][end] = 0;
        }
        pclose(pipe);
    }
    for (s32 i = 0; i < count; ++i) {
        if (frameText[i][0] && std::strncmp(frameText[i], "?? ", 3) != 0)
            continue;
        // dladdr leaves dl unset for an address outside any module, such as llvmpipe's compiled shaders.
        Dl_info dl{};
        if (dladdr(reinterpret_cast<void *>(frames[i]), &dl) && dl.dli_sname) {
            int status = 0;
            char *name = abi::__cxa_demangle(dl.dli_sname, nullptr, nullptr, &status);
            std::snprintf(frameText[i], frameTextSize, "%s", name ? name : dl.dli_sname);
            std::free(name);
        } else {
            std::snprintf(frameText[i], frameTextSize, "%s", dl.dli_fname ? dl.dli_fname : "?");
        }
    }
}
#else
void symbolize(const std::uintptr_t *frames, s32 count) {
    const HANDLE process = GetCurrentProcess();
    for (s32 i = 0; i < count; ++i) {
        alignas(SYMBOL_INFO) char buffer[sizeof(SYMBOL_INFO) + 256];
        auto *symbol = reinterpret_cast<SYMBOL_INFO *>(buffer);
        symbol->SizeOfStruct = sizeof(SYMBOL_INFO);
        symbol->MaxNameLen = 255;
        DWORD64 offset = 0;
        IMAGEHLP_LINE64 line{};
        line.SizeOfStruct = sizeof line;
        DWORD column = 0;
        if (!SymFromAddr(process, frames[i], &offset, symbol))
            std::snprintf(frameText[i], frameTextSize, "?");
        else if (SymGetLineFromAddr64(process, frames[i], &column, &line))
            std::snprintf(frameText[i], frameTextSize, "%s at %s:%lu", symbol->Name, line.FileName, line.LineNumber);
        else
            std::snprintf(frameText[i], frameTextSize, "%s+0x%llx", symbol->Name, static_cast<unsigned long long>(offset));
    }
}
#endif

/// Writes the stack section from the symbolized frames; the game functions on it go to whereText.
void addStack(const std::uintptr_t *frames, s32 count) {
    add("Stack\n");
    for (s32 i = 0; i < count; ++i) {
        const GameFunction *f = findGameFunction(frameText[i]);
        if (f) {
            add("  #%d %p %s [game %08X, ida %08X]\n", i, reinterpret_cast<void *>(frames[i]), frameText[i], f->game, f->ida);
            const u32 length = static_cast<u32>(std::strlen(whereText));
            if (length < 120)
                std::snprintf(whereText + length, sizeof whereText - length, "%s%s", length ? " < " : "", getName(f->name));
        } else {
            add("  #%d %p %s\n", i, reinterpret_cast<void *>(frames[i]), frameText[i]);
        }
    }
}

void addBuildSection() {
    add("Build\n");
    const u32 count = infoCount.load();
    for (u32 i = 0; i < count; ++i)
        add("  %s: %s\n", info[i].key, info[i].value);
}

void addGameState() {
    add("Game state\n");
    const GameRun &run = getGameRun();
    add("  frames: %u\n", run.frames);
    if (vblankCount)
        add("  vblanks: %llu\n", static_cast<unsigned long long>(vblankCount(vblankContext)));
    const u32 addresses[3] = {smtTable_getStateAddress(0), smtTable_getStateAddress(1), smtTable_getStateAddress(2)};
    const u8 *state = reinterpret_cast<const u8 *>(static_cast<std::uintptr_t>(addresses[0]));
    add("  scene state: %u, mode %u (bytes %02X %02X %02X %02X)\n", state[0], state[1], state[0], state[1], state[2], state[3]);
    const u32 *location = reinterpret_cast<const u32 *>(static_cast<std::uintptr_t>(addresses[1]));
    add("  location: scene %u, x %d, z %d, dir %u, mode %u, event %u, index %u\n", location[1], static_cast<s32>(location[2]),
        static_cast<s32>(location[3]), location[4], location[6], location[7], location[8]);
    const u32 *slots = reinterpret_cast<const u32 *>(static_cast<std::uintptr_t>(addresses[2]));
    add("  overlay slots (current, previous):");
    for (u32 i = 0; i < 2; ++i)
        add(" %d/%d", static_cast<s32>(slots[i * 2]), static_cast<s32>(slots[i * 2 + 1]));
    add("\n");
}

void addLogTail() {
    add("Last log lines\n");
    if (reportSize - reportLength > 70000)
        reportLength += getLogTail(report + reportLength, 65000);
}

void addThreads() {
    if (!threadCount)
        return;
    add("Other threads\n");
    for (u32 t = 0; t < threadCount; ++t) {
        const ThreadDump &dump = threadDumps[t];
        add("  thread %d %s\n", dump.id, dump.name);
        symbolize(dump.frames, dump.count);
        for (s32 i = 0; i < dump.count; ++i)
            add("    #%d %p %s\n", i, reinterpret_cast<void *>(dump.frames[i]), frameText[i]);
    }
}

constexpr const char *crashScreenOption = "--crash-screen=";
#ifdef _WIN32
wchar_t crashScreenLine[32768];
u32 crashScreenTail = 0;  ///< where the report path goes: after the executable and the option
wchar_t crashScreenArgs[32768];  ///< the original arguments, quoted
#else
constexpr u32 maxCrashScreenArgs = 256;
char crashScreenExe[512];
char crashScreenArg[sizeof reportPath + 32];
char crashPidArg[32];
char *crashScreenArgv[maxCrashScreenArgs + 4];
posix_spawnattr_t crashScreenAttributes;  ///< no blocked signals: the handler may run with some blocked
#endif

/// Builds the crash screen's command line: this executable with --crash-pid=, --crash-screen= and the original
/// arguments.
void prepareCrashScreen(const std::string &exe, std::span<char *const> args) {
#ifdef _WIN32
    const std::wstring program = getCommandLine(exe, args.first(std::min<std::size_t>(args.size(), 1)));
    const std::wstring rest = getCommandLine(L"", args);
    const std::wstring head = program + L" --crash-pid=" + std::to_wstring(GetCurrentProcessId()) + L" \"" +
        std::wstring(crashScreenOption, crashScreenOption + std::strlen(crashScreenOption));
    if (head.size() + rest.size() + std::size(reportPath) + 4 >= std::size(crashScreenLine))
        return;
    std::wmemcpy(crashScreenLine, head.c_str(), head.size());
    crashScreenTail = static_cast<u32>(head.size());
    // rest starts with the empty executable's quotes.
    std::wmemcpy(crashScreenArgs, rest.c_str() + 2, rest.size() - 2);
    crashScreenArgs[rest.size() - 2] = 0;
#else
    std::snprintf(crashScreenExe, sizeof crashScreenExe, "%s", exe.c_str());
    crashScreenArgv[0] = crashScreenExe;
    std::snprintf(crashPidArg, sizeof crashPidArg, "--crash-pid=%d", getpid());
    crashScreenArgv[1] = crashPidArg;
    crashScreenArgv[2] = crashScreenArg;
    u32 count = 3;
    for (std::size_t i = 1; i < args.size() && count < maxCrashScreenArgs + 3; ++i)
        crashScreenArgv[count++] = args[i];
    crashScreenArgv[count] = nullptr;
    posix_spawnattr_init(&crashScreenAttributes);
    sigset_t signals;
    sigemptyset(&signals);
    posix_spawnattr_setsigmask(&crashScreenAttributes, &signals);
    posix_spawnattr_setflags(&crashScreenAttributes, POSIX_SPAWN_SETSIGMASK);
#endif
}

/// Starts this executable with --crash-screen= of the report: a new process, whose window and GPU device work after
/// a fault in this one.
void startCrashScreen() {
    if (!playerRun || !reportPath[0])
        return;
#ifdef _WIN32
    if (!crashScreenTail)
        return;
    u32 end = crashScreenTail;
    end += static_cast<u32>(MultiByteToWideChar(CP_ACP, 0, reportPath, -1, crashScreenLine + end,
        static_cast<s32>(std::size(reportPath))));
    if (end == crashScreenTail)
        return;
    crashScreenLine[end - 1] = L'"';
    std::wmemcpy(crashScreenLine + end, crashScreenArgs, std::wcslen(crashScreenArgs) + 1);
    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process{};
    if (CreateProcessW(nullptr, crashScreenLine, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
    }
#else
    if (!crashScreenArgv[0])
        return;
    std::snprintf(crashScreenArg, sizeof crashScreenArg, "%s%s", crashScreenOption, reportPath);
    pid_t pid;
    posix_spawn(&pid, crashScreenExe, nullptr, &crashScreenAttributes, crashScreenArgv, environ);
#endif
}

/// Hands the fault to the handler crashpad installed, which writes a minidump, or the report to the upload function.
void passOn(const FaultContext *fault) {
#ifdef _WIN32
    if (fault && previousFilter) {
        previousFilter(const_cast<EXCEPTION_POINTERS *>(fault));
        return;
    }
#else
    if (fault && havePrevious)
        for (u32 i = 0; i < std::size(fatalSignals); ++i) {
            const struct sigaction &previous = previousActions[i];
            if (fatalSignals[i] != fault->number || !(previous.sa_flags & SA_SIGINFO) || !previous.sa_sigaction)
                continue;
            // The handler returns after the dump; a signal it raises again stays blocked until _exit.
            previous.sa_sigaction(fault->number, fault->details, fault->context);
            return;
        }
#endif
    if (uploadCrash)
        uploadCrash(causeText);
}

/// Writes the copies of the report and the log tail that an upload sends, without home paths, names and emails.
void writeScrubbedCopies(const char *text, u32 textLength) {
    static char scrubbed[reportSize * 2];
    char path[600];
    u32 length = scrubPersonalData(text, textLength, scrubbed, sizeof scrubbed);
    std::snprintf(path, sizeof path, "%s/%s", logFolder, lastCrashName);
    writeFile(path, scrubbed, length, false);
    static char logText[1 << 18];
    u32 logLength = 0;
    if (std::FILE *file = std::fopen(getLogPath(), "rb")) {
        std::fseek(file, 0, SEEK_END);
        const long size = std::ftell(file);
        std::fseek(file, size > static_cast<long>(sizeof logText - 1) ? size - static_cast<long>(sizeof logText - 1) : 0, SEEK_SET);
        logLength = static_cast<u32>(std::fread(logText, 1, sizeof logText - 1, file));
        std::fclose(file);
    }
    static char scrubbedLog[1 << 18];
    length = scrubPersonalData(logText, logLength, scrubbedLog, sizeof scrubbedLog);
    std::snprintf(path, sizeof path, "%s/%s", logFolder, lastLogName);
    writeFile(path, scrubbedLog, length, false);
}

s32 getThreadId();

/// The safety net of a player run: a game access to the null page (PS1 kernel RAM, which the port does not map) reads
/// 0 and drops a write, and the game goes on. The faulting instruction's base (or index) register is moved by
/// nullZone's address, so the access lands in nullZone; one single step later the register is put back.
alignas(4096) u8 nullZone[0x20000];
constexpr u32 nullZoneClear = 256;  ///< bytes cleared around the access after each step, which a write may change
constexpr u32 maxNullSites = 64, nullSiteFrames = 16;

struct NullSite {
    std::atomic<std::uintptr_t> pc{0};
    std::uintptr_t address;
    bool write;
    std::uintptr_t frames[nullSiteFrames];
    s32 count;
    std::atomic<bool> ready{false};
    bool reported;
};
NullSite nullSites[maxNullSites];
std::atomic<u32> nullSitesReady{0};
u32 nullSitesReported = 0;
void (*uploadWarning)(const char *cause) = nullptr;

/// The register a step moved into nullZone, to put back after it.
struct NullStep {
    bool active;
    s32 reg;
    u64 original;
    u64 moved;
    std::uintptr_t zoneAddress;
};
SMT_THREAD_LOCAL NullStep nullStep;

/// The registers of a memory operand in encoding order; -1 for none.
struct MemoryOperand {
    s32 base = -1;
    s32 index = -1;
    u32 scale = 1;
};

/// Decodes the ModRM memory operand of the instruction at `code`. False when it has none, or one relative to rip or a
/// segment.
bool decodeMemoryOperand(const u8 *code, MemoryOperand &out) {
    u32 i = 0;
    for (;; ++i) {
        const u8 prefix = code[i];
        if (prefix == 0x64 || prefix == 0x65)
            return false;
        if (prefix != 0x66 && prefix != 0x67 && prefix != 0xF0 && prefix != 0xF2 && prefix != 0xF3 && prefix != 0x2E &&
            prefix != 0x36 && prefix != 0x3E && prefix != 0x26)
            break;
    }
    bool rexX = false, rexB = false;
    if ((code[i] & 0xF0) == 0x40) {
        rexX = code[i] & 2;
        rexB = code[i] & 1;
        ++i;
    }
    if (code[i] == 0xC5) {
        i += 3;    // C5, R vvvv L pp, opcode
    } else if (code[i] == 0xC4) {
        rexX = !(code[i + 1] & 0x40);
        rexB = !(code[i + 1] & 0x20);
        i += 4;    // C4, RXB mmmmm, W vvvv L pp, opcode
    } else if (code[i] == 0x0F) {
        const u8 opcode = code[i + 1];
        if (opcode == 0x38 || opcode == 0x3A)
            i += 3;
        else if ((opcode >= 0x80 && opcode <= 0x8F) || (opcode >= 0xC8 && opcode <= 0xCF) || opcode == 0x05 ||
                 opcode == 0x0B || opcode == 0x31 || opcode == 0xA2 || opcode == 0x77)
            return false;
        else
            i += 2;
    } else {
        const u8 opcode = code[i];
        const bool modrm = (opcode < 0x40 && (opcode & 7) < 4) || opcode == 0x63 || opcode == 0x69 || opcode == 0x6B ||
            (opcode >= 0x80 && opcode <= 0x8F) || opcode == 0xC0 || opcode == 0xC1 || opcode == 0xC6 || opcode == 0xC7 ||
            (opcode >= 0xD0 && opcode <= 0xD3) || (opcode >= 0xD8 && opcode <= 0xDF) || opcode == 0xF6 ||
            opcode == 0xF7 || opcode == 0xFE || opcode == 0xFF;
        if (!modrm)
            return false;
        ++i;
    }
    const u8 modrm = code[i];
    const u32 mod = modrm >> 6, rm = modrm & 7;
    if (mod == 3 || (mod == 0 && rm == 5))
        return false;
    if (rm != 4) {
        out.base = static_cast<s32>(rm | (rexB ? 8 : 0));
        return true;
    }
    const u8 sib = code[i + 1];
    out.scale = 1u << (sib >> 6);
    if (const s32 index = static_cast<s32>(((sib >> 3) & 7) | (rexX ? 8 : 0)); index != 4)
        out.index = index;
    if (!((sib & 7) == 5 && mod == 0))
        out.base = static_cast<s32>((sib & 7) | (rexB ? 8 : 0));
    return out.base >= 0 || out.index >= 0;
}

bool isNullSiteKnown(std::uintptr_t pc) {
    for (const NullSite &site : nullSites)
        if (const std::uintptr_t known = site.pc.load(); known == pc || !known)
            return known == pc;
    return true;
}

/// Records the first access of the instruction at `pc` for reportNullAccesses.
void recordNullSite(std::uintptr_t pc, std::uintptr_t address, bool write, const std::uintptr_t *frames, s32 count) {
    for (NullSite &site : nullSites) {
        std::uintptr_t expected = 0;
        if (site.pc.load() == pc)
            return;
        if (!site.pc.compare_exchange_strong(expected, pc)) {
            if (expected == pc)
                return;
            continue;
        }
        site.address = address;
        site.write = write;
        site.count = std::min<s32>(count, nullSiteFrames);
        std::memcpy(site.frames, frames, sizeof(std::uintptr_t) * static_cast<u32>(site.count));
        site.ready.store(true);
        nullSitesReady.fetch_add(1);
        return;
    }
}

/// Moves the memory operand of the instruction at `pc` into nullZone in `registers` (rax..r15 in encoding order) and
/// starts a single step. @return false when the instruction has no operand to move
bool startNullStep(u64 *const *registers, std::uintptr_t pc, std::uintptr_t address) {
    MemoryOperand operand;
    if (pc < nullPageEnd || nullStep.active || !decodeMemoryOperand(reinterpret_cast<const u8 *>(pc), operand))
        return false;
    const u64 zone = reinterpret_cast<std::uintptr_t>(nullZone);
    const s32 reg = operand.base >= 0 ? operand.base : operand.index;
    const u64 shift = operand.base >= 0 ? zone : zone / operand.scale;
    nullStep = {true, reg, *registers[reg], *registers[reg] + shift, zone + address};
    *registers[reg] = nullStep.moved;
    return true;
}

/// Ends the step: puts the moved register back unless the instruction loaded it, and clears what a write changed.
void endNullStep(u64 *const *registers) {
    if (*registers[nullStep.reg] == nullStep.moved)
        *registers[nullStep.reg] = nullStep.original;
    const std::uintptr_t zone = reinterpret_cast<std::uintptr_t>(nullZone);
    const std::uintptr_t start = std::max(zone, nullStep.zoneAddress - nullZoneClear / 2);
    std::memset(reinterpret_cast<void *>(start), 0, std::min<std::uintptr_t>(nullZoneClear, zone + sizeof nullZone - start));
    nullStep.active = false;
}

bool isNullNetAccess(std::uintptr_t address) {
    return playerRun && address < nullPageEnd && getThreadId() == gameThreadId.load();
}

#ifndef _WIN32
/// The registers of `context` in encoding order (rax, rcx, rdx, rbx, rsp, rbp, rsi, rdi, r8-r15).
void getRegisters(ucontext_t *context, u64 *(&registers)[16]) {
    constexpr s32 order[16] = {REG_RAX, REG_RCX, REG_RDX, REG_RBX, REG_RSP, REG_RBP, REG_RSI, REG_RDI, REG_R8, REG_R9,
        REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15};
    for (u32 i = 0; i < 16; ++i)
        registers[i] = reinterpret_cast<u64 *>(&context->uc_mcontext.gregs[order[i]]);
}
#else
void getRegisters(CONTEXT *context, u64 *(&registers)[16]) {
    for (u32 i = 0; i < 16; ++i)
        registers[i] = reinterpret_cast<u64 *>(&context->Rax + i);
}
#endif
constexpr u64 trapFlag = 0x100;


[[noreturn]] void endProcess() {
#ifdef _WIN32
    TerminateProcess(GetCurrentProcess(), crashExitCode);
    for (;;) {}
#else
    _exit(crashExitCode);
#endif
}

/// A fault while the report was being written: keeps the report so far, or writes the cause, which is known, then
/// the second fault with its frames as module offsets, and starts the crash screen.
[[noreturn]] void finishNested(const char *kind, const std::uintptr_t *frames, s32 count) {
    char text[4096];
    s32 length = reportHeaded ? 0 : std::snprintf(text, sizeof text, "Crash report\n  %s\n  where: %s\n", causeText,
        whereText[0] ? whereText : "not in game code");
    length += std::snprintf(text + length, sizeof text - length, "\nA second fault stopped the crash handler while it "
        "wrote this report.\n  second fault: %s\n", kind);
    for (s32 i = 0; i < count && length > 0 && length < static_cast<s32>(sizeof text) - 200; ++i) {
#ifdef _WIN32
        length += std::snprintf(text + length, sizeof text - length, "  #%d %p\n", i, reinterpret_cast<void *>(frames[i]));
#else
        Dl_info dl{};
        if (dladdr(reinterpret_cast<void *>(frames[i]), &dl) && dl.dli_fname)
            length += std::snprintf(text + length, sizeof text - length, "  #%d %s+0x%lx\n", i, dl.dli_fname,
                frames[i] - reinterpret_cast<std::uintptr_t>(dl.dli_fbase));
        else
            length += std::snprintf(text + length, sizeof text - length, "  #%d %p\n", i, reinterpret_cast<void *>(frames[i]));
#endif
    }
    const u32 size = static_cast<u32>(std::clamp<s32>(length, 0, sizeof text - 1));
    if (reportHeaded && reportLength + size < reportSize) {
        std::memcpy(report + reportLength, text, size);
        reportLength += size;
    } else {
        std::memcpy(report, text, size);
        reportLength = size;
    }
    if (reportPath[0])
        writeFile(reportPath, report, reportLength, false);
    std::fwrite(report, 1, reportLength, stderr);
    startCrashScreen();
    endProcess();
}

/// Writes the report for a fault described by `cause`, with the stack from `frames`. `fault` is null for a fault
/// without a context.
[[noreturn]] void finish(const char *kind, std::uintptr_t *frames, s32 count, const FaultContext *fault = nullptr) {
    const s32 self = getThreadId();
    s32 owner = 0;
    if (!crashingThread.compare_exchange_strong(owner, self)) {
        if (owner == self)
            finishNested(kind, frames, count);
        // Another thread is writing the report and ends the process.
        for (;;)
            std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    std::snprintf(causeText, sizeof causeText, "%s", kind);
    if (const char *error = getLastError(); error[0] && std::strncmp(kind, "abort", 5) == 0)
        std::snprintf(causeText, sizeof causeText, "%s (%s)", kind, error);
    const std::time_t now = std::time(nullptr);
    char stamp[32];
    std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&now));
    if (logFolder[0])
        std::snprintf(reportPath, sizeof reportPath, "%s/crash-%s.txt", logFolder, stamp);
    whereText[0] = 0;
    symbolize(frames, count);
    if (faultInReport) {
        static volatile s32 zero = 0;
        *reinterpret_cast<volatile s32 *>(static_cast<std::uintptr_t>(zero + 8)) = 1;
    }
    // The stack is rendered first so whereText is known for the header.
    const u32 stackStart = reportLength;
    addStack(frames, count);
    static char stackText[16384];
    const u32 stackLength = std::min<u32>(reportLength - stackStart, sizeof stackText - 1);
    std::memcpy(stackText, report + stackStart, stackLength);
    stackText[stackLength] = 0;
    reportLength = 0;
    add("Crash report\n  %s\n  where: %s\n\n", causeText, whereText[0] ? whereText : "not in game code");
    reportHeaded = true;
    addBuildSection();
    add("\n");
    reportLength += std::snprintf(report + reportLength, reportSize - reportLength, "%s\n", stackText);
    addThreads();
    addGameState();
    add("\n");
    addLogTail();
    if (reportPath[0]) {
        writeFile(reportPath, report, reportLength, false);
        writeScrubbedCopies(report, reportLength);
    }
    std::fwrite(report, 1, reportLength, stderr);
    std::fflush(stderr);
    startCrashScreen();
    passOn(fault);
    endProcess();
}

#ifndef _WIN32
const char *getSignalName(s32 number) {
    switch (number) {
    case SIGSEGV: return "segmentation fault (SIGSEGV)";
    case SIGBUS: return "bus error (SIGBUS)";
    case SIGILL: return "illegal instruction (SIGILL)";
    case SIGFPE: return "arithmetic error (SIGFPE)";
    case SIGABRT: return "abort (SIGABRT)";
    case SIGTRAP: return "trace trap (SIGTRAP)";
    default: return "signal";
    }
}

/// A null access in a player run moves to nullZone and goes on. @return whether it did
bool continueNullAccess(siginfo_t *details, ucontext_t *context) {
    const auto address = reinterpret_cast<std::uintptr_t>(details->si_addr);
    if (!isNullNetAccess(address))
        return false;
    u64 *registers[16];
    getRegisters(context, registers);
    const auto pc = static_cast<std::uintptr_t>(context->uc_mcontext.gregs[REG_RIP]);
    if (!startNullStep(registers, pc, address))
        return false;
    context->uc_mcontext.gregs[REG_EFL] |= trapFlag;
    if (!isNullSiteKnown(pc)) {
        void *raw[nullSiteFrames + 4];
        const s32 count = backtrace(raw, nullSiteFrames + 4);
        std::uintptr_t frames[nullSiteFrames + 4];
        s32 first = 0;
        for (s32 i = 0; i < count; ++i) {
            frames[i] = reinterpret_cast<std::uintptr_t>(raw[i]);
            if (frames[i] == pc)
                first = i;
        }
        recordNullSite(pc, address, context->uc_mcontext.gregs[REG_ERR] & 2, frames + first, count - first);
    }
    return true;
}

void onSignal(s32 number, siginfo_t *details, void *context) {
    if (number == SIGSEGV && continueNullAccess(details, static_cast<ucontext_t *>(context)))
        return;
    void *raw[maxFrames];
    const s32 count = backtrace(raw, maxFrames);
    std::uintptr_t frames[maxFrames];
    for (s32 i = 0; i < count; ++i)
        frames[i] = reinterpret_cast<std::uintptr_t>(raw[i]);
    // The frames start in the handler; the interrupted instruction is the first one the game's code is on.
    const auto rip = static_cast<std::uintptr_t>(static_cast<ucontext_t *>(context)->uc_mcontext.gregs[REG_RIP]);
    s32 first = 0;
    for (s32 i = 0; i < count; ++i)
        if (frames[i] == rip)
            first = i;
    char kind[160];
    const auto address = reinterpret_cast<std::uintptr_t>(details->si_addr);
    if (number == SIGABRT)
        std::snprintf(kind, sizeof kind, "abort");
    else if (number == SIGSEGV && address < nullPageEnd)
        describeNullAccess(kind, sizeof kind, address);
    else if (number == SIGSEGV && isGuardAccess(address))
        describeGuardAccess(kind, sizeof kind, address);
    else
        std::snprintf(kind, sizeof kind, "%s at address %p", getSignalName(number), details->si_addr);
    const FaultContext fault{number, details, context};
    finish(kind, frames + first, count - first, &fault);
}

/// The single step after a null access ends here; any other trap is a crash.
void onTrap(s32 number, siginfo_t *details, void *context) {
    auto *state = static_cast<ucontext_t *>(context);
    if (!nullStep.active) {
        onSignal(number, details, context);
        return;
    }
    u64 *registers[16];
    getRegisters(state, registers);
    endNullStep(registers);
    state->uc_mcontext.gregs[REG_EFL] &= ~static_cast<greg_t>(trapFlag);
}

void installTrapHandler() {
    if (!playerRun)
        return;
    struct sigaction action{};
    action.sa_sigaction = onTrap;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    sigaction(SIGTRAP, &action, nullptr);
}

ThreadDump dumpSnapshot;
std::atomic<bool> dumpReady{false};

void onDumpSignal(s32, siginfo_t *, void *context) {
    void *raw[maxFrames];
    const s32 count = backtrace(raw, maxFrames);
    const auto rip = static_cast<std::uintptr_t>(static_cast<ucontext_t *>(context)->uc_mcontext.gregs[REG_RIP]);
    s32 first = 0;
    for (s32 i = 0; i < count; ++i)
        if (reinterpret_cast<std::uintptr_t>(raw[i]) == rip)
            first = i;
    dumpSnapshot.count = std::min<s32>(count - first, threadFrames);
    for (s32 i = 0; i < dumpSnapshot.count; ++i)
        dumpSnapshot.frames[i] = reinterpret_cast<std::uintptr_t>(raw[first + i]);
    dumpReady.store(true);
}

void installSignals() {
    stack_t alt{};
    alt.ss_sp = signalStack;
    alt.ss_size = sizeof signalStack;
    sigaltstack(&alt, nullptr);
    struct sigaction action{};
    action.sa_sigaction = onSignal;
    // A fault inside the handler enters it again (finishNested) instead of killing the process without a report.
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    for (const s32 number : fatalSignals)
        sigaction(number, &action, nullptr);
    installTrapHandler();
    action.sa_sigaction = onDumpSignal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_RESTART;
    sigaction(SIGUSR2, &action, nullptr);
    void *prime[1];
    backtrace(prime, 1);
}

s32 getThreadId() { return static_cast<s32>(syscall(SYS_gettid)); }

// Asks every thread but the caller for its stack with SIGUSR2, one at a time.
void captureThreads() {
    threadCount = 0;
    DIR *dir = opendir("/proc/self/task");
    if (!dir)
        return;
    const s32 self = getThreadId();
    while (const dirent *entry = readdir(dir)) {
        const s32 id = std::atoi(entry->d_name);
        if (id <= 0 || id == self || threadCount >= maxThreads)
            continue;
        ThreadDump &dump = threadDumps[threadCount++];
        dump = {};
        dump.id = id;
        char path[64];
        std::snprintf(path, sizeof path, "/proc/self/task/%d/comm", id);
        if (std::FILE *comm = std::fopen(path, "r")) {
            if (std::fgets(dump.name, sizeof dump.name, comm))
                dump.name[std::strcspn(dump.name, "\n")] = 0;
            std::fclose(comm);
        }
        dumpReady.store(false);
        syscall(SYS_tgkill, getpid(), id, SIGUSR2);
        for (s32 wait = 0; wait < 500 && !dumpReady.load(); ++wait)
            usleep(1000);
        if (dumpReady.load()) {
            dump.count = dumpSnapshot.count;
            std::memcpy(dump.frames, dumpSnapshot.frames, sizeof dump.frames);
        }
    }
    closedir(dir);
}
#else
std::atomic<bool> unwinding{false};  // the hang report's stack walk catches its own faults

LONG WINAPI onException(EXCEPTION_POINTERS *pointers) {
    const EXCEPTION_RECORD *record = pointers->ExceptionRecord;
    CONTEXT context = *pointers->ContextRecord;
    std::uintptr_t frames[maxFrames];
    s32 count = 0;
    STACKFRAME64 frame{};
    frame.AddrPC = {context.Rip, 0, AddrModeFlat};
    frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
    while (count < static_cast<s32>(maxFrames) && StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), GetCurrentThread(),
               &frame, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
        frames[count++] = static_cast<std::uintptr_t>(frame.AddrPC.Offset);
    if (!count)
        frames[count++] = reinterpret_cast<std::uintptr_t>(record->ExceptionAddress);
    char kind[160];
    if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2
        && record->ExceptionInformation[1] < nullPageEnd)
        describeNullAccess(kind, sizeof kind, record->ExceptionInformation[1]);
    else if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2
        && isGuardAccess(record->ExceptionInformation[1]))
        describeGuardAccess(kind, sizeof kind, record->ExceptionInformation[1]);
    else
        std::snprintf(kind, sizeof kind, "exception %08lX at address %p", record->ExceptionCode, record->ExceptionAddress);
    finish(kind, frames, count, pointers);
}

s32 walkContext(CONTEXT context, std::uintptr_t *frames, s32 maxCount);

/// A null access in a player run moves to nullZone and goes on. @return whether it did
bool continueNullAccess(EXCEPTION_POINTERS *pointers) {
    const EXCEPTION_RECORD *record = pointers->ExceptionRecord;
    if (record->NumberParameters < 2 || record->ExceptionInformation[0] == 8 || !isNullNetAccess(record->ExceptionInformation[1]))
        return false;
    CONTEXT *context = pointers->ContextRecord;
    const CONTEXT original = *context;
    const std::uintptr_t pc = context->Rip, address = record->ExceptionInformation[1];
    u64 *registers[16];
    getRegisters(context, registers);
    if (!startNullStep(registers, pc, address))
        return false;
    context->EFlags |= trapFlag;
    if (!isNullSiteKnown(pc)) {
        std::uintptr_t frames[nullSiteFrames];
        recordNullSite(pc, address, record->ExceptionInformation[0] == 1, frames, walkContext(original, frames, nullSiteFrames));
    }
    return true;
}

// Called before the stack is searched for handlers, which fails on the game thread's switched stack.
LONG WINAPI onFirstChance(EXCEPTION_POINTERS *pointers) {
    if (unwinding)
        return EXCEPTION_CONTINUE_SEARCH;
    switch (pointers->ExceptionRecord->ExceptionCode) {
    case EXCEPTION_SINGLE_STEP:
        if (!nullStep.active)
            return EXCEPTION_CONTINUE_SEARCH;
        {
            u64 *registers[16];
            getRegisters(pointers->ContextRecord, registers);
            endNullStep(registers);
            pointers->ContextRecord->EFlags &= ~static_cast<DWORD>(trapFlag);
        }
        return EXCEPTION_CONTINUE_EXECUTION;
    case EXCEPTION_ACCESS_VIOLATION:
        if (continueNullAccess(pointers))
            return EXCEPTION_CONTINUE_EXECUTION;
        return onException(pointers);
    case EXCEPTION_IN_PAGE_ERROR:
    case EXCEPTION_ILLEGAL_INSTRUCTION:
    case EXCEPTION_PRIV_INSTRUCTION:
    case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_INVALID_OPERATION:
    case EXCEPTION_STACK_OVERFLOW:
        return onException(pointers);
    default:
        return EXCEPTION_CONTINUE_SEARCH;
    }
}

s32 getThreadId() { return static_cast<s32>(GetCurrentThreadId()); }

// Walks the unwind tables from `context` without allocating, for a suspended thread.
s32 walkContext(CONTEXT context, std::uintptr_t *frames, s32 maxCount) {
    s32 count = 0;
    while (count < maxCount && context.Rip) {
        frames[count++] = static_cast<std::uintptr_t>(context.Rip);
        DWORD64 base;
        RUNTIME_FUNCTION *entry = RtlLookupFunctionEntry(context.Rip, &base, nullptr);
        if (!entry)
            break;
        void *handlerData;
        DWORD64 frame;
        // Unwind data of game code on its own stack can be wrong; the rest of the report matters more.
        unwinding = true;
        bool failed = false;
        __try {
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, context.Rip, entry, &context, &handlerData, &frame, nullptr);
        } __except (EXCEPTION_EXECUTE_HANDLER) {
            failed = true;
        }
        unwinding = false;
        if (failed)
            break;
    }
    return count;
}

// Suspends every thread but the caller in turn and walks its stack.
void captureThreads() {
    threadCount = 0;
    const HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
        return;
    THREADENTRY32 entry{};
    entry.dwSize = sizeof entry;
    for (BOOL ok = Thread32First(snapshot, &entry); ok; ok = Thread32Next(snapshot, &entry)) {
        if (entry.th32OwnerProcessID != GetCurrentProcessId() || entry.th32ThreadID == GetCurrentThreadId() ||
            threadCount >= maxThreads)
            continue;
        const HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT, FALSE, entry.th32ThreadID);
        if (!thread)
            continue;
        ThreadDump &dump = threadDumps[threadCount++];
        dump = {};
        dump.id = static_cast<s32>(entry.th32ThreadID);
        CONTEXT context{};
        context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER;
        if (SuspendThread(thread) != static_cast<DWORD>(-1)) {
            if (GetThreadContext(thread, &context))
                dump.count = walkContext(context, dump.frames, threadFrames);
            ResumeThread(thread);
        }
        CloseHandle(thread);
    }
    CloseHandle(snapshot);
}

void onAbortSignal(s32) {
    CONTEXT start;
    RtlCaptureContext(&start);
    // The code crashpad gives an abort, so the minidump has this thread's state.
    EXCEPTION_RECORD record{};
    record.ExceptionCode = STATUS_FATAL_APP_EXIT;
    record.ExceptionAddress = reinterpret_cast<void *>(start.Rip);
    EXCEPTION_POINTERS pointers{&record, &start};
    CONTEXT context = start;
    std::uintptr_t frames[maxFrames];
    s32 count = 0;
    STACKFRAME64 frame{};
    frame.AddrPC = {context.Rip, 0, AddrModeFlat};
    frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
    while (count < static_cast<s32>(maxFrames) && StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), GetCurrentThread(),
               &frame, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
        frames[count++] = static_cast<std::uintptr_t>(frame.AddrPC.Offset);
    finish("abort", frames, count, &pointers);
}
#endif

[[noreturn]] void onTerminate() {
    std::uintptr_t frames[maxFrames];
    s32 count = 0;
#ifdef _WIN32
    CONTEXT context;
    RtlCaptureContext(&context);
    STACKFRAME64 frame{};
    frame.AddrPC = {context.Rip, 0, AddrModeFlat};
    frame.AddrFrame = {context.Rbp, 0, AddrModeFlat};
    frame.AddrStack = {context.Rsp, 0, AddrModeFlat};
    while (count < static_cast<s32>(maxFrames) && StackWalk64(IMAGE_FILE_MACHINE_AMD64, GetCurrentProcess(), GetCurrentThread(),
               &frame, &context, nullptr, SymFunctionTableAccess64, SymGetModuleBase64, nullptr))
        frames[count++] = static_cast<std::uintptr_t>(frame.AddrPC.Offset);
#else
    void *raw[maxFrames];
    count = backtrace(raw, maxFrames);
    for (s32 i = 0; i < count; ++i)
        frames[i] = reinterpret_cast<std::uintptr_t>(raw[i]);
#endif
    const s32 skip = std::min(count, 2);
    finish("unhandled C++ exception", frames + skip, count - skip);
}

// The game thread's stack heads the report; the other threads follow it.
[[noreturn]] void reportHang(const char *name, u32 seconds) {
    captureThreads();
    std::uintptr_t frames[maxFrames];
    s32 count = 0;
    for (u32 t = 0; t < threadCount; ++t) {
        if (threadDumps[t].id != gameThreadId.load())
            continue;
        count = threadDumps[t].count;
        std::memcpy(frames, threadDumps[t].frames, sizeof(std::uintptr_t) * static_cast<u32>(count));
        threadDumps[t] = threadDumps[--threadCount];
        break;
    }
    char kind[80];
    std::snprintf(kind, sizeof kind, "hang: no %s for %u s", name, seconds);
    finish(kind, frames, count);
}
}

void installCrashHandlers(const std::string &logDir, bool player, const std::string &userName, const std::string &exe,
    std::span<char *const> args) {
    std::snprintf(logFolder, sizeof logFolder, "%s", logDir.c_str());
    readScrubNames(userName);
    playerRun = player;
    getFunctionIndex();
#ifdef _WIN32
    SymSetOptions(SYMOPT_UNDNAME | SYMOPT_LOAD_LINES);
    char exeFolder[MAX_PATH];
    const DWORD length = GetModuleFileNameA(nullptr, exeFolder, sizeof exeFolder);
    for (DWORD i = length; i > 0 && exeFolder[i - 1] != '\\'; --i)
        exeFolder[i - 1] = 0;
    SymInitialize(GetCurrentProcess(), exeFolder, TRUE);
    SetUnhandledExceptionFilter(onException);
    AddVectoredExceptionHandler(1, onFirstChance);
    std::signal(SIGABRT, onAbortSignal);
    _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
#else
    installSignals();
    const ssize_t length = readlink("/proc/self/exe", exePath, sizeof exePath - 1);
    exePath[length > 0 ? length : 0] = 0;
    utsname name;
    if (!uname(&name))
        setCrashInfo("os", std::string(name.sysname) + " " + name.release + " " + name.machine);
#endif
    if (player)
        prepareCrashScreen(exe, args);
    std::set_terminate(onTerminate);
    setCrashInfo("build", std::string(__DATE__ " " __TIME__ " ") + SMT_BUILD_KIND);
    setCrashInfo("version", smtVersion);
}

void registerCrashThread() {
#ifndef _WIN32
    static SMT_THREAD_LOCAL char stack[1 << 16];
    stack_t alt{};
    alt.ss_sp = stack;
    alt.ss_size = sizeof stack;
    sigaltstack(&alt, nullptr);
#endif
}

void takeBackCrashHandlers() {
#ifdef _WIN32
    previousFilter = SetUnhandledExceptionFilter(onException);
    std::signal(SIGABRT, onAbortSignal);
#else
    struct sigaction action{};
    action.sa_sigaction = onSignal;
    action.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&action.sa_mask);
    for (u32 i = 0; i < std::size(fatalSignals); ++i)
        sigaction(fatalSignals[i], &action, &previousActions[i]);
    installTrapHandler();
    havePrevious = true;
#endif
}

void setCrashUpload(void (*upload)(const char *cause), void (*warn)(const char *cause)) {
    uploadCrash = upload;
    uploadWarning = warn;
}

void reportNullAccesses() {
    if (nullSitesReady.load() == nullSitesReported)
        return;
    for (NullSite &site : nullSites) {
        if (!site.ready.load() || site.reported)
            continue;
        site.reported = true;
        ++nullSitesReported;
        symbolize(site.frames, site.count);
        std::string where, stack;
        for (s32 i = 0; i < site.count; ++i) {
            const GameFunction *f = findGameFunction(frameText[i]);
            if (f && where.size() < 120)
                where += (where.empty() ? "" : " < ") + std::string(getName(f->name));
            stack += std::format("  #{} {:#x} {}", i, site.frames[i], frameText[i]);
            stack += f ? std::format(" [game {:08X}, ida {:08X}]\n", f->game, f->ida) : "\n";
        }
        if (where.empty())
            where = "not in game code";
        const std::string cause = std::format("null pointer {} at {:08X} (PS1 kernel RAM), the game went on {}",
            site.write ? "write" : "read", static_cast<u32>(site.address), site.write ? "without it" : "with 0");
        logWarning("%s; where: %s", cause.c_str(), where.c_str());
        std::string text = std::format("Null access report\n  {}\n  where: {}\n\nBuild\n", cause, where);
        for (u32 i = 0; i < std::min(infoCount.load(), maxInfo); ++i)
            text += std::format("  {}: {}\n", info[i].key, info[i].value);
        text += "\nStack\n" + stack;
        if (logFolder[0]) {
            const std::time_t now = std::time(nullptr);
            char stamp[32];
            std::strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", std::localtime(&now));
            const std::string path = std::format("{}/null-access-{}-{}.txt", logFolder, stamp, nullSitesReported);
            writeFile(path.c_str(), text.data(), static_cast<u32>(text.size()), false);
            writeScrubbedCopies(text.data(), static_cast<u32>(text.size()));
        }
        if (uploadWarning)
            std::thread([warn = uploadWarning, cause] { warn(cause.c_str()); }).detach();
    }
}

void setCrashInfo(const char *key, const std::string &value) {
    const u32 index = infoCount.fetch_add(1);
    if (index >= maxInfo) {
        infoCount = maxInfo;
        return;
    }
    std::snprintf(info[index].key, sizeof info[index].key, "%s", key);
    std::snprintf(info[index].value, sizeof info[index].value, "%s", value.c_str());
}

void setCrashGameThread() { gameThreadId = getThreadId(); }

void startHangWatch(std::span<const HangCounter> counters, u32 seconds) {
    if (seconds == 0 || counters.empty())
        return;
    watchStop = false;
    watchThread = std::thread([seconds, watched = std::vector<HangCounter>(counters.begin(), counters.end())] {
        using Clock = std::chrono::steady_clock;
        std::vector<u64> last(watched.size());
        std::vector<Clock::time_point> changed(watched.size(), Clock::now());
        for (std::size_t i = 0; i < watched.size(); ++i)
            last[i] = watched[i].getCount(watched[i].context);
        while (!watchStop) {
            std::this_thread::sleep_for(std::chrono::milliseconds(100));
            const auto now = Clock::now();
            const bool held = watchHolds.load() != 0;
            for (std::size_t i = 0; i < watched.size(); ++i) {
                const u64 count = watched[i].getCount(watched[i].context);
                if (count != last[i] || held) {
                    last[i] = count;
                    changed[i] = now;
                } else if (now - changed[i] >= std::chrono::seconds(seconds)) {
                    reportHang(watched[i].name, seconds);
                }
            }
        }
    });
}

HangWatchHold::HangWatchHold() { watchHolds.fetch_add(1); }

HangWatchHold::~HangWatchHold() { watchHolds.fetch_sub(1); }

void stopHangWatch() {
    watchStop = true;
    if (watchThread.joinable())
        watchThread.join();
}

void setStartupErrorDialog(void (*show)(const std::string &title, const std::string &text)) { showStartupError = show; }

void setCrashVblankSource(u64 (*getCount)(void *), void *context) {
    vblankCount = getCount;
    vblankContext = context;
}

void failStartup(const std::string &text) {
    logError("%s", text.c_str());
    // The dialog's own window can fail to open and end up here again.
    static std::atomic<bool> showing{false};
    if (playerRun && showStartupError && !showing.exchange(true))
        showStartupError(appName, text + "\n\nLog: " + (getLogPath()[0] ? getLogPath() : "(none)"));
    std::exit(1);
}

#ifndef _WIN32
namespace {
/// Starts a thread that calls usleep in a loop from an anonymous executable page, where dladdr finds no module.
void startJitThread() {
    // sub rsp, 8; loop: mov edi, 10000; mov rax, usleep; call rax; jmp loop
    u8 code[] = {0x48, 0x83, 0xEC, 0x08, 0xBF, 0x10, 0x27, 0, 0, 0x48, 0xB8, 0, 0, 0, 0, 0, 0, 0, 0, 0xFF, 0xD0, 0xEB, 0xED};
    const auto sleep = reinterpret_cast<std::uintptr_t>(&usleep);
    std::memcpy(code + 11, &sleep, sizeof sleep);
    void *page = mmap(nullptr, 4096, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (page == MAP_FAILED)
        return;
    std::memcpy(page, code, sizeof code);
    mprotect(page, 4096, PROT_READ | PROT_EXEC);
    std::thread([page] { reinterpret_cast<void (*)()>(page)(); }).detach();
}
}
#endif

SMT_NO_SANITIZE_UNDEFINED void makeFault(const std::string &kind) {
    static volatile s32 zero = 0;
    logInfo("making fault %s", kind.c_str());
    if (kind == "segv")
        *reinterpret_cast<volatile s32 *>(static_cast<std::uintptr_t>(zero + 8)) = 1;
    else if (kind == "abort")
        std::abort();
    else if (kind == "fpe")
        __asm__ volatile("div %0" : : "r"(static_cast<u32>(zero)), "a"(1u), "d"(0u));
    else if (kind == "trap")
        SMT_TRAP();
    else if (kind == "terminate")
        throw 1;
    else if (kind == "hang" || kind == "hang-window")
        for (;;)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    else if (kind == "badread")
        a2cBadRead(0x80000100, 0x80010000);
    else if (kind == "badwrite")
        a2cCheckRange(static_cast<u32>(reinterpret_cast<std::uintptr_t>(&makeFault)), 4, A2C_WRITE, 0x80010000);
    else if (kind == "reportfault") {
        faultInReport = true;
        *reinterpret_cast<volatile s32 *>(static_cast<std::uintptr_t>(zero + 8)) = 1;
    }
    else if (kind == "nullread")    // a write and a read of the null page, three times: each site is reported once
#pragma clang loop unroll(disable)
        for (s32 i = 0; i < 3; ++i) {
            *reinterpret_cast<volatile s32 *>(static_cast<std::uintptr_t>(zero + 0x10)) = 7;
            logInfo("null read gave %d", *reinterpret_cast<volatile s32 *>(static_cast<std::uintptr_t>(zero + 0x10)));
        }
    else if (kind == "overrun")    // a game write past the end of game memory, as msgScrollPages once made
        *reinterpret_cast<volatile u8 *>(getGuardPage().data()) = 0;
#ifndef _WIN32
    else if (kind == "gotwrite") {
        // A game write past the end of game memory once reached the GOT, and the handler's next libc call faulted.
        volatile u64 *slot = reinterpret_cast<volatile u64 *>(_GLOBAL_OFFSET_TABLE_) + 3;
        *slot = *slot;
    }
    else if (kind == "hang-jit") {
        // A thread in code outside any module, as llvmpipe's compiled shaders are, then a game hang.
        startJitThread();
        for (;;)
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
#endif
    else
        logError("unknown fault %s", kind.c_str());
}
}
