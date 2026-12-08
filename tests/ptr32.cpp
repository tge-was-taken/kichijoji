#define DOCTEST_CONFIG_IMPLEMENT
#include "memory.h"
#include "types.h"
#include <doctest.h>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

using namespace smt;

// The marked unit tests/ptr32_game.c. Native code sees game memory as integers only.
extern "C" {
u32 getNodeSize();
u32 getBlockSize();
u32 getBlockAddress();
u32 getVisitAddress();
u32 getWordsAddress();
u32 visitNodes();
u32 readWord(u32 address);
void writeWord(u32 address, u32 value);
u32 narrowLocal();
}

TEST_CASE("marked pointers are 32 bits, so the PS1 layout holds") {
    CHECK(getNodeSize() == 12);
    CHECK(getBlockSize() == 36);
}

TEST_CASE("pointer words in data hold the 32-bit host addresses of their targets") {
    Memory memory;
    const GameAddr block = getBlockAddress();
    CHECK(memory.getAddress(memory.getPointer(block, getBlockSize())) == block);
    CHECK(readWord(block + 20 + 4) == block + 8);  // first.next = &tail
    CHECK(readWord(block + 8 + 4) == 0);  // tail.next
    CHECK(readWord(block + 20 + 8) == getVisitAddress());
    CHECK(readWord(block + 8 + 8) == getVisitAddress());
    CHECK(readWord(block + 32) == block + 4);  // money = &head[4]
}

TEST_CASE("game code follows 32-bit links and calls through 32-bit function pointers") {
    const GameAddr block = getBlockAddress();
    CHECK(visitNodes() == 11 + 12);
    CHECK(readWord(block + 20) == 11);
    writeWord(block + 8, 5);
    CHECK(visitNodes() == 21 + 15);
}

namespace {
// Each mode does what a sanitizer or the narrowing check must report; ctest matches the report.
s32 runMode(const char *mode) {
    if (!std::strcmp(mode, "overflow")) {
        std::printf("read %08x\n", readWord(getWordsAddress() + 16));
        return 0;
    }
    if (!std::strcmp(mode, "race")) {
        const GameAddr address = getWordsAddress();
        std::thread other([address] {
            for (u32 i = 0; i < 1000; i++)
                writeWord(address, i);
        });
        for (u32 i = 0; i < 1000; i++)
            writeWord(address, i);
        other.join();
        return 0;
    }
    if (!std::strcmp(mode, "narrow")) {
        // ctest counts a signal as a crash before it reads the output, so the abort becomes an exit.
        std::signal(SIGABRT, [](s32) { std::_Exit(1); });
        std::printf("read %u\n", narrowLocal());
        return 0;
    }
    std::fprintf(stderr, "%s: unknown mode %s\n", __func__, mode);
    return 2;
}
}

int main(int argc, char **argv) {
    if (argc == 2 && argv[1][0] != '-')
        return runMode(argv[1]);
    return doctest::Context(argc, argv).run();
}
