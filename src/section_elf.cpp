#include "compiler.h"
#include "log.h"
#include "memory.h"
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <sys/mman.h>

extern "C" {
// Defined by the linker.
extern smt::u8 __start_smt_data[];
extern smt::u8 __stop_smt_data[];
extern const smt::u8 __executable_start[];
extern const smt::u8 _end[];
// cmake/guard_page.ld, linked into executables with game data.
SMT_WEAK extern smt::u8 smtGuardPage[];
}

namespace smt {
namespace {
constexpr std::uintptr_t guardPageSize = 0x1000;

#if SMT_ADDRESS_SANITIZER
/// LeakSanitizer's check at exit scans game memory and the guard page after it.
void unprotectGuardPage() {
    const std::span<u8> guard = getGuardPage();
    if (mprotect(guard.data(), guard.size(), PROT_READ))
        logError("%s: mprotect: %s", __func__, std::strerror(errno));
}
#endif
}

std::span<u8> getGameSection() { return {__start_smt_data, __stop_smt_data}; }

std::span<const u8> getHostImage() { return {__executable_start, _end}; }

std::span<u8> getGuardPage() {
    if (!smtGuardPage)
        return {};
    return {smtGuardPage, guardPageSize};
}

void protectGuardPage() {
    const std::span<u8> guard = getGuardPage();
    if (guard.empty())
        return;
    const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(__stop_smt_data);
    if (reinterpret_cast<std::uintptr_t>(guard.data()) != ((end + guardPageSize - 1) & ~(guardPageSize - 1))) {
        logError("%s: guard page at %p, not the page after game data (end %p)", __func__,
            static_cast<void *>(guard.data()), static_cast<void *>(__stop_smt_data));
        std::abort();
    }
    if (mprotect(guard.data(), guard.size(), PROT_NONE)) {
        logError("%s: mprotect: %s", __func__, std::strerror(errno));
        std::abort();
    }
#if SMT_ADDRESS_SANITIZER
    // Registered after LeakSanitizer's own handler, so it runs before the leak check.
    std::atexit(unprotectGuardPage);
#endif
}
}
