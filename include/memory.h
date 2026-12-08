#pragma once
#include "types.h"
#include <cstddef>
#include <span>

/// include/a2c.h's A2cAccess.
enum A2cAccess { A2C_READ, A2C_WRITE };
/// Aborts naming the range unless it is game memory (include/a2c.h).
extern "C" void a2cCheckRange(smt::u32 address, smt::u32 size, A2cAccess access, smt::u32 pc);

namespace smt {
inline constexpr u32 scratchpadSize = 0x400;
/// The heap InitGame gives memInit on the PS1: past the overlay window up to the stack, 80125800-801F8000.
inline constexpr u32 heapSize = 0xD2800;
/// The main stack InitGame reserves below the top of RAM.
inline constexpr u32 stackSize = 0x8000;
/// Bits of a GPU packet tag that hold the link to the next packet.
inline constexpr u32 linkMask = 0x00FFFFFF;
/// Largest game data section a 24-bit link can address.
inline constexpr std::size_t maxSectionSize = linkMask + 1;

/// The bounds of the smt_data section as the linker placed it (section_elf.cpp, section_coff.cpp).
std::span<u8> getGameSection();
/// The executable's image, whose data native code may hand to game code to read (section_elf.cpp, section_coff.cpp).
std::span<const u8> getHostImage();
/// The page after the smt_data section; empty in an executable without game data (section_elf.cpp, section_coff.cpp).
std::span<u8> getGuardPage();
/// Makes the guard page fault on any access, so a game write past the end of game memory stops there instead of
/// changing host data. Aborts if the page is not the first whole page after the section.
void protectGuardPage();
/// The stack of the game thread the caller runs on, which holds translated functions' frames; empty on other threads.
std::span<u8> getThreadStack();
void setThreadStack(std::span<u8> stack);

/// Game memory: the smt_data section, which holds every game symbol plus the scratchpad, heap and main stack. It lies
/// below 4 GiB, so a 32-bit game pointer holds a host address, and is smaller than 16 MiB, so the low 24 bits of an
/// address pick one address in it. One instance per process.
struct Memory {
    /// Aborts if the section lies above 4 GiB or spans 16 MiB or more.
    Memory();
    Memory(const Memory &) = delete;
    Memory &operator=(const Memory &) = delete;
    /// Host pointer for a game address range inside the section; aborts on any other range.
    void *getPointer(GameAddr address, std::size_t size) const;
    /// Game address of a host object inside the section; aborts on any other pointer.
    GameAddr getAddress(const void *pointer) const;
    /// The address in the section whose low 24 bits are link, as DrawOTag follows a packet tag.
    GameAddr getLinkAddress(u32 link) const;
    std::span<u8> getSection() const { return section; }
    std::span<u8> getScratchpad() const;
    std::span<u8> getHeap() const;
    std::span<u8> getStack() const;

private:
    std::span<u8> section;
};
}
