#include "compiler.h"
#include "memory.h"
#include "thread.h"
#include <doctest.h>
#include <cstdint>

using namespace smt;

namespace {
// A game global with a pointer to another, as generated data holds a symbol reference.
SMT_GAME_DATA u32 target[4] = {1, 2, 3, 4};

std::uintptr_t getHostAddress(const void *pointer) { return reinterpret_cast<std::uintptr_t>(pointer); }
}

TEST_CASE("game data lies below 4 GiB in one section under 16 MiB") {
    Memory memory;
    const auto section = memory.getSection();
    CHECK(getHostAddress(section.data() + section.size()) <= UINT32_MAX);
    CHECK(section.size() < maxSectionSize);
    for (const auto part : {memory.getScratchpad(), memory.getHeap(), memory.getStack()}) {
        CHECK(part.data() >= section.data());
        CHECK(part.data() + part.size() <= section.data() + section.size());
    }
    CHECK(memory.getScratchpad().size() == scratchpadSize);
    CHECK(memory.getHeap().size() == heapSize);
    CHECK(memory.getStack().size() == stackSize);
}

TEST_CASE("a 32-bit game pointer is the host address") {
    Memory memory;
    const GameAddr address = memory.getAddress(&target[2]);
    CHECK(address == getHostAddress(&target[2]));
    CHECK(*static_cast<u32 *>(memory.getPointer(address, sizeof(u32))) == 3);
    *static_cast<u32 *>(memory.getPointer(memory.getAddress(memory.getHeap().data()), 4)) = 0x12345678;
    CHECK(memory.getHeap()[0] == 0x78);
}

TEST_CASE("a 24-bit packet link selects one address in the section") {
    Memory memory;
    const u8 *const points[] = {memory.getSection().data(), memory.getHeap().data() + 8,
        memory.getStack().data() + stackSize - 4, reinterpret_cast<const u8 *>(&target[1])};
    for (const u8 *at : points) {
        const GameAddr address = memory.getAddress(at);
        CHECK(memory.getLinkAddress(address & linkMask) == address);
        CHECK(memory.getLinkAddress(0x04000000 | (address & linkMask)) == address);  // length byte above the link
    }
}

TEST_CASE("a game thread's stack lies below 4 GiB and holds a deep frame") {
    std::uintptr_t local = 0;
    std::uintptr_t deep = 0;
    {
        GameThread thread([&] {
            volatile u8 frame[gameStackSize / 2];
            frame[0] = 1;
            frame[sizeof frame - 1] = 2;
            local = reinterpret_cast<std::uintptr_t>(&frame[sizeof frame - 1]);
            deep = frame[0] + frame[sizeof frame - 1];
        });
    }
    CHECK(local < UINT32_MAX);
    CHECK(deep == 3);
}
