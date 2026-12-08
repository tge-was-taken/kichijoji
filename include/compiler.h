#pragma once

/// The game data section. Generated data uses the same section name. COFF has no section bound
/// symbols: the suffix after $ orders the pieces of one output section, and memory.cpp defines the first and last.
#ifdef _WIN32
#define SMT_DATA_SECTION "smt_data$m"
#else
#define SMT_DATA_SECTION "smt_data"
#endif
/// Places a definition in the game data section.
#define SMT_GAME_DATA __attribute__((section(SMT_DATA_SECTION), aligned(16)))
/// The first block of the section: page aligned, so the section starts on a page and every block's pages are the same
/// in every build (the replay protects whole pages). The other blocks stay packed: code reads across block ends.
#define SMT_GAME_DATA_PAGE __attribute__((section(SMT_DATA_SECTION), aligned(4096)))

/// The linker symbol of a game function whose name the host also defines (memcpy, rand, printf): `game.<name>`, so
/// neither side calls the other's. Goes after a declarator.
#define SMT_GAME_SYMBOL(name) __asm__("game." #name)

/// Checks the arguments of a printf-style function: the format string is argument fmt_index, the first value first_index.
#define SMT_PRINTF(fmt_index, first_index) __attribute__((format(printf, fmt_index, first_index)))
/// Variable arguments in code built without libc headers (-nostdinc).
#define SMT_VA_LIST __builtin_va_list
#define SMT_VA_START(list, last) __builtin_va_start(list, last)
#define SMT_VA_ARG(list, type) __builtin_va_arg(list, type)
#define SMT_VA_END(list) __builtin_va_end(list)
/// Storage with one copy per thread.
#define SMT_THREAD_LOCAL thread_local
/// The function never returns.
#define SMT_NORETURN __attribute__((noreturn))
/// 1 in AddressSanitizer builds.
#if defined(__SANITIZE_ADDRESS__)
#define SMT_ADDRESS_SANITIZER 1
#elif defined(__has_feature)
#if __has_feature(address_sanitizer)
#define SMT_ADDRESS_SANITIZER 1
#endif
#endif
#ifndef SMT_ADDRESS_SANITIZER
#define SMT_ADDRESS_SANITIZER 0
#endif
/// The function may do undefined behavior on purpose (crash tests).
#define SMT_NO_SANITIZE_UNDEFINED __attribute__((no_sanitize("undefined")))
/// Stops the program with an illegal instruction.
#define SMT_TRAP() __builtin_trap()
/// The byte offset of a member, in code built without libc headers (-nostdinc).
#define SMT_OFFSETOF(type, member) __builtin_offsetof(type, member)
/// The address of the current function's frame.
#define SMT_FRAME_ADDRESS() __builtin_frame_address(0)
/// Defines a kept, 16-byte aligned variable in the named section.
#define SMT_SECTION_VARIABLE(section_name) __attribute__((section(section_name), aligned(16), used))
/// Defines a kept, page aligned variable in the named section.
#define SMT_SECTION_PAGE(section_name) __attribute__((section(section_name), aligned(4096), used))
/// A symbol that may be undefined at link time; its address is then null.
#define SMT_WEAK __attribute__((weak))
/// Exports a symbol from the executable, for drivers that look it up (Windows only).
#define SMT_EXPORT __attribute__((dllexport))
/// Calls fn with the variable's address when it goes out of scope.
#define SMT_CLEANUP(fn) __attribute__((cleanup(fn)))
/// a2cBadRead aborts; in the access check build (SMT_CHECK_ACCESS) it logs and returns, and the caller reads 0.
#ifdef SMT_CHECK_ACCESS
#define SMT_BAD_READ_NORETURN
#else
#define SMT_BAD_READ_NORETURN SMT_NORETURN
#endif
