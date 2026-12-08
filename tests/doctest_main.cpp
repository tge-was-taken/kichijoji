// doctest's implementation includes windows.h, whose names clash with the game's, so it has its own unit.
#define DOCTEST_CONFIG_IMPLEMENT
#include <doctest.h>
#include "game.h"

int main(int argc, char **argv) {
#ifdef SMT_DISC_DIR
    // Tests that read game data see the disc's bytes, as the game does after its startup fill.
    smt::fillGameData(SMT_DISC_DIR, false);
#endif
    return doctest::Context(argc, argv).run();
}
