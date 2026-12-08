#include "compiler.h"
#include "log.h"
#include "memory.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>

extern "C" {
// Blocks of the generated game data (tools/data.cs).
extern smt::u8 smtData_scratchpad[smt::scratchpadSize];
extern smt::u8 smtData_heap[smt::heapSize];
extern smt::u8 smtData_stack[smt::stackSize];
}

namespace smt {
namespace {
std::uintptr_t getHostAddress(const void *pointer) { return reinterpret_cast<std::uintptr_t>(pointer); }

SMT_THREAD_LOCAL std::span<u8> threadStack;
}

std::span<u8> getThreadStack() { return threadStack; }

void setThreadStack(std::span<u8> stack) { threadStack = stack; }

Memory::Memory() : section(getGameSection()) {
    if (getHostAddress(section.data() + section.size()) > UINT32_MAX || section.size() >= maxSectionSize) {
        logError("%s: game data at %p+%zx, needs to end below 4 GiB and span under 16 MiB", __func__,
            static_cast<void *>(section.data()), section.size());
        std::abort();
    }
    protectGuardPage();
}

void *Memory::getPointer(GameAddr address, std::size_t size) const {
    const std::uintptr_t start = getHostAddress(section.data());
    if (address < start || size > section.size() || address - start > section.size() - size) {
        logError("%s: %08x+%zx outside game data", __func__, address, size);
        std::abort();
    }
    return reinterpret_cast<void *>(std::uintptr_t{address});
}

GameAddr Memory::getAddress(const void *pointer) const {
    const std::uintptr_t address = getHostAddress(pointer);
    const std::uintptr_t start = getHostAddress(section.data());
    if (address < start || address - start >= section.size()) {
        logError("%s: %p outside game data", __func__, pointer);
        std::abort();
    }
    return static_cast<GameAddr>(address);
}

GameAddr Memory::getLinkAddress(u32 link) const {
    const auto start = static_cast<GameAddr>(getHostAddress(section.data()));
    return start + ((link - start) & linkMask);
}

std::span<u8> Memory::getScratchpad() const { return smtData_scratchpad; }
std::span<u8> Memory::getHeap() const { return smtData_heap; }
std::span<u8> Memory::getStack() const { return smtData_stack; }
}

/// Called by the ptr32-lower check when marked code stores a host address at or above 4 GiB in a 32-bit pointer.
extern "C" std::uint32_t smtPtr32Narrow(void *pointer, const char *site) {
    logError("%s: high pointer %p at %s", __func__, pointer, site);
    std::abort();
}

/// Called by the stub of a game function that has no body yet.
extern "C" [[noreturn]] void smtMissingCall(const char *name) {
    logError("%s: %s", __func__, name);
    std::abort();
}
