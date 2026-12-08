// Native runtime the translated code calls (include/a2c.h): failures and the debug check of indirect calls.
#include "log.h"
#include "functions.h"
#include "memory.h"
#include "table.h"
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>

using namespace smt;

extern "C" [[noreturn]] void a2cBreak(u32 pc) {
    logError("%s: break at %08X", __func__, pc);
    std::abort();
}

extern "C" [[noreturn]] void a2cBadJump(u32 value, u32 pc) {
    logError("%s: jump table value %08X at %08X", __func__, value, pc);
    std::abort();
}

extern "C" SMT_BAD_READ_NORETURN void a2cBadRead(u32 address, u32 pc) {
    logError("%s: read of %08X at %08X, whose PS1 value is unknown", __func__, address, pc);
#ifndef SMT_CHECK_ACCESS
    std::abort();
#endif
}

namespace {
bool isInside(u32 address, u32 size, std::span<const u8> range) {
    const std::uintptr_t start = reinterpret_cast<std::uintptr_t>(range.data());
    return address >= start && address - start <= range.size() && size <= range.size() - (address - start);
}
}

extern "C" void a2cCheckRange(u32 address, u32 size, A2cAccess access, u32 pc) {
    const bool write = access == A2C_WRITE;
    if (isInside(address, size, getGameSection()) || isInside(address, size, getThreadStack()) ||
        (!write && isInside(address, size, getHostImage())))
        return;
    logError("%s: %s of %u bytes at %08X at %08X, outside game memory", __func__, write ? "write" : "read", size,
             address, pc);
    std::abort();
}

/// Returns address when it is the host body of a game function; aborts naming the call site otherwise.
extern "C" u32 a2cCheckFunc(u32 address, u32 pc) {
    const FunctionIndex &index = getFunctionIndex();
    if (!index.getGame(address)) {
        logError("%s: call at %08X through %08X, which is no game function", __func__, pc, address);
        std::abort();
    }
    return address;
}
