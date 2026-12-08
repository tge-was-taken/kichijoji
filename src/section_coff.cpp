#include "compiler.h"
#include "log.h"
#include "memory.h"
#include <cstdint>
#include <cstdlib>
#include <windows.h>

// The $a and $z pieces sort before and after every $m piece (SMT_DATA_SECTION) in the linked section, and the guard
// page's $zz piece after them.
extern "C" {
SMT_SECTION_VARIABLE("smt_data$a") smt::u8 smtSectionFirst;
SMT_SECTION_VARIABLE("smt_data$z") smt::u8 smtSectionEnd;
SMT_SECTION_PAGE("smt_data$zz") smt::u8 smtGuardPage[0x1000];
extern IMAGE_DOS_HEADER __ImageBase;
}

namespace smt {
std::span<u8> getGameSection() { return {&smtSectionFirst, &smtSectionEnd}; }

std::span<const u8> getHostImage() {
    const u8 *base = reinterpret_cast<const u8 *>(&__ImageBase);
    const auto *headers = reinterpret_cast<const IMAGE_NT_HEADERS *>(base + __ImageBase.e_lfanew);
    return {base, headers->OptionalHeader.SizeOfImage};
}

std::span<u8> getGuardPage() { return smtGuardPage; }

void protectGuardPage() {
    const std::uintptr_t end = reinterpret_cast<std::uintptr_t>(&smtSectionEnd);
    if (reinterpret_cast<std::uintptr_t>(smtGuardPage) != ((end + sizeof smtGuardPage - 1) & ~(sizeof smtGuardPage - 1))) {
        logError("%s: guard page at %p, not the page after game data (end %p)", __func__,
            static_cast<void *>(smtGuardPage), static_cast<void *>(&smtSectionEnd));
        std::abort();
    }
    DWORD old;
    if (!VirtualProtect(smtGuardPage, sizeof smtGuardPage, PAGE_NOACCESS, &old)) {
        logError("%s: VirtualProtect: error %lu", __func__, GetLastError());
        std::abort();
    }
}
}
