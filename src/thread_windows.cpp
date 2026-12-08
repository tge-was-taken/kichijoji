#include "log.h"
#include "thread.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <exception>
#include <iterator>
#include <mutex>
#include <windows.h>

/// The exception code of a C++ throw (libunwind's SEH unwinder).
constexpr DWORD cxxThrowCode = 0x20474343;

/// The frame handler of runGameStack: a throw nothing caught on the game stack ends in std::terminate with the throw's
/// frames still on the stack. Without it the dispatch walks past the stack switch, finds no valid frame and the process
/// ends without a crash report.
extern "C" EXCEPTION_DISPOSITION stopUncaughtThrow(EXCEPTION_RECORD *record, void *, CONTEXT *, void *) {
    if (record->ExceptionCode == cxxThrowCode && !(record->ExceptionFlags & EXCEPTION_UNWINDING))
        std::terminate();
    return ExceptionContinueSearch;
}

/// Calls runOnStack(context) in a frame whose handler is stopUncaughtThrow; the first frame on the game stack.
extern "C" void runGameStack(void *context);
__asm__(R"(
    .text
    .globl runGameStack
    .def runGameStack; .scl 2; .type 32; .endef
    .seh_proc runGameStack
runGameStack:
    subq $40, %rsp
    .seh_stackalloc 40
    .seh_handler stopUncaughtThrow, @except
    .seh_endprologue
    callq runOnStack
    nop
    addq $40, %rsp
    retq
    .seh_endproc
)");

namespace smt {
namespace {
/// Game stacks lie below 2 GiB, as MAP_32BIT places them on Linux.
constexpr std::uintptr_t stackLimitAddress = 0x80000000;
constexpr std::uintptr_t lowestStackAddress = 0x10000000;
constexpr std::uintptr_t allocationGranularity = 0x10000;
constexpr std::size_t guardSize = 0x10000;
constexpr u32 reservedStackCount = 4;

[[noreturn]] void fail(const char *call) {
    logError("%s: error %lu", call, GetLastError());
    std::abort();
}

/// The first free range of `size` bytes in [lowestStackAddress, stackLimitAddress), reserved, or null.
void *reserveFirstFree(std::size_t size) {
    MEMORY_BASIC_INFORMATION info;
    for (std::uintptr_t at = lowestStackAddress; at + size <= stackLimitAddress
         && VirtualQuery(reinterpret_cast<void *>(at), &info, sizeof info);
         at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize) {
        const std::uintptr_t start = (at + allocationGranularity - 1) & ~(allocationGranularity - 1);
        const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize;
        if (info.State != MEM_FREE || end < start + size || start + size > stackLimitAddress)
            continue;
        // Another thread may take the range between the query and the call.
        if (void *range = VirtualAlloc(reinterpret_cast<void *>(start), size, MEM_RESERVE, PAGE_NOACCESS))
            return range;
    }
    return nullptr;
}

/// Logs the used ranges below stackLimitAddress, one line per allocation, naming the module of an image.
void logLowMap() {
    MEMORY_BASIC_INFORMATION info;
    std::uintptr_t base = 0, size = 0;
    DWORD type = 0;
    const auto flush = [&] {
        if (!size)
            return;
        char name[MAX_PATH] = "";
        if (type == MEM_IMAGE)
            GetModuleFileNameA(reinterpret_cast<HMODULE>(base), name, sizeof name);
        logError("  %08llx-%08llx %s %s", static_cast<unsigned long long>(base), static_cast<unsigned long long>(base + size),
            type == MEM_IMAGE ? "image" : type == MEM_MAPPED ? "mapped" : "private", name);
        size = 0;
    };
    for (std::uintptr_t at = allocationGranularity; at < stackLimitAddress && VirtualQuery(reinterpret_cast<void *>(at), &info, sizeof info);
         at = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize) {
        const auto allocation = reinterpret_cast<std::uintptr_t>(info.AllocationBase);
        if (info.State == MEM_FREE || allocation != base)
            flush();
        if (info.State == MEM_FREE)
            continue;
        if (!size) {
            base = allocation;
            type = info.Type;
        }
        size = reinterpret_cast<std::uintptr_t>(info.BaseAddress) + info.RegionSize - base;
    }
    flush();
}

/// Stack ranges reserved before main, while the low address space is still empty: GPU drivers later reserve up to
/// 1 GiB of it at a random address, which left no free 1 MiB below the image base on some starts.
struct ReservedStacks {
    std::mutex mutex;
    u8 *base = static_cast<u8 *>(reserveFirstFree(gameStackSize * reservedStackCount));
    bool used[reservedStackCount] = {};
};
ReservedStacks reservedStacks;

bool isReservedStack(void *stack) {
    const u8 *base = reservedStacks.base;
    return base && stack >= base && stack < base + gameStackSize * reservedStackCount;
}

/// A committed stack below 2 GiB: a reserved one if one is free, else the first free range.
void *allocateLowStack() {
    void *stack = nullptr;
    {
        std::lock_guard hold(reservedStacks.mutex);
        for (u32 i = 0; reservedStacks.base && i < reservedStackCount && !stack; ++i)
            if (!reservedStacks.used[i]) {
                reservedStacks.used[i] = true;
                stack = reservedStacks.base + gameStackSize * i;
            }
    }
    if (!stack)
        stack = reserveFirstFree(gameStackSize);
    if (!stack) {
        logError("%s: no free %zu bytes below %llx; used ranges:", __func__, gameStackSize,
            static_cast<unsigned long long>(stackLimitAddress));
        logLowMap();
        std::abort();
    }
    if (!VirtualAlloc(stack, gameStackSize, MEM_COMMIT, PAGE_READWRITE))
        fail("VirtualAlloc");
    return stack;
}

void freeLowStack(void *stack) {
    if (!isReservedStack(stack)) {
        VirtualFree(stack, 0, MEM_RELEASE);
        return;
    }
    VirtualFree(stack, gameStackSize, MEM_DECOMMIT);
    std::lock_guard hold(reservedStacks.mutex);
    reservedStacks.used[(static_cast<u8 *>(stack) - reservedStacks.base) / gameStackSize] = false;
}

struct Start {
    GameThread *thread;
    void *top;
    void *limit;
};

}
}

extern "C" void runOnStack(void *context) {
    using namespace smt;
    const Start start = *static_cast<Start *>(context);
    // Windows checks exception frames against the thread's stack bounds.
    auto *tib = reinterpret_cast<NT_TIB *>(NtCurrentTeb());
    void *oldBase = tib->StackBase;
    void *oldLimit = tib->StackLimit;
    tib->StackBase = start.top;
    tib->StackLimit = start.limit;
    start.thread->runBody();
    tib->StackBase = oldBase;
    tib->StackLimit = oldLimit;
}

namespace smt {
namespace {
/// Calls function(argument) with the stack pointer at top (16-byte aligned).
void callOnStack(void *top, void (*function)(void *), void *argument) {
    __asm__ volatile(
        "movq %%rsp, %%rbx\n\t"
        "movq %[top], %%rsp\n\t"
        "subq $32, %%rsp\n\t"
        "callq *%[function]\n\t"
        "movq %%rbx, %%rsp"
        : "+c"(argument)
        : [top] "r"(top), [function] "r"(function)
        : "rbx", "rax", "rdx", "r8", "r9", "r10", "r11", "memory", "cc", "xmm0", "xmm1", "xmm2", "xmm3", "xmm4", "xmm5");
}

DWORD WINAPI runThread(void *context) {
    Start *start = static_cast<Start *>(context);
    callOnStack(start->top, runGameStack, start);
    delete start;
    return 0;
}
}

GameThread::GameThread(std::function<void()> body) : body(std::move(body)) {
    stack = allocateLowStack();
    // The lowest pages are the guard: an overflow faults instead of reaching other memory.
    DWORD old;
    if (!VirtualProtect(stack, guardSize, PAGE_NOACCESS, &old))
        fail("VirtualProtect");
    auto *start = new Start{this, static_cast<char *>(stack) + gameStackSize, static_cast<char *>(stack) + guardSize};
    HANDLE thread = CreateThread(nullptr, 64 * 1024, runThread, start, 0, nullptr);
    if (!thread)
        fail("CreateThread");
    handle = reinterpret_cast<std::uintptr_t>(thread);
    joinable = true;
}

GameThread::~GameThread() {
    join();
    freeLowStack(stack);
}

void GameThread::join() {
    if (!joinable)
        return;
    joinable = false;
    HANDLE thread = reinterpret_cast<HANDLE>(handle);
    if (WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0)
        fail("WaitForSingleObject");
    CloseHandle(thread);
}

void setThreadName(const char *name) {
    wchar_t wide[16];
    std::size_t i = 0;
    for (; name[i] && i + 1 < std::size(wide); ++i)
        wide[i] = static_cast<wchar_t>(name[i]);
    wide[i] = 0;
    SetThreadDescription(GetCurrentThread(), wide);
}
}
