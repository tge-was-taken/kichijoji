#include "bug.h"
#include "config.h"
#include <array>
#include <atomic>

namespace smt {
namespace {
// Set from the settings on the window thread, read by game code on the game thread.
std::array<std::atomic<bool>, BUG_COUNT> fixedBugs{};
}

void applyBugSettings(const PlaySettings &play) {
    for (u32 i = 0; i < BUG_COUNT; i++) {
        const BugEntry &entry = bugEntries[i];
        const bool fixed = entry.hasFix && (entry.breaking ? play.fixBreakingBugs : play.fixBehaviourBugs);
        fixedBugs[i].store(fixed, std::memory_order_relaxed);
    }
}
}

extern "C" smt::s32 smtIsBugFixed(smt::u32 id) {
    return id < BUG_COUNT && smt::fixedBugs[id].load(std::memory_order_relaxed);
}
