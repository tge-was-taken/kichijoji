#pragma once
#include "types.h"
#include <array>
#include <atomic>
#include <cinttypes>
#include <chrono>
#include <cstdio>
#include <thread>

namespace smt {
/// What the game thread waited on. vsync is the game's own pacing; the others are host work it waited for.
enum class StallKind : u8 { vsync, submit, readback, cd, card, spu, mask, log, count };

/// Time the game thread spent waiting, by kind, since the last frame line (--stall-log).
struct StallClock {
    std::atomic<std::thread::id> gameThread{};
    std::array<u64, static_cast<u32>(StallKind::count)> ns{};
    std::chrono::steady_clock::time_point frameStart{};
    std::FILE *file = nullptr;

    bool isTiming() const { return std::this_thread::get_id() == gameThread.load(std::memory_order_acquire) && file; }
    void add(StallKind kind, std::chrono::steady_clock::duration time) {
        ns[static_cast<u32>(kind)] += static_cast<u64>(std::chrono::duration_cast<std::chrono::nanoseconds>(time).count());
    }
    /// Writes frame `frame`'s line: its wall time then each kind's wait, in microseconds.
    void writeFrame(u32 frame) {
        const auto now = std::chrono::steady_clock::now();
        if (frameStart != std::chrono::steady_clock::time_point{}) {
            std::fprintf(file, "%u %" PRId64, frame,
                static_cast<s64>(std::chrono::duration_cast<std::chrono::microseconds>(now - frameStart).count()));
            for (u64 each : ns)
                std::fprintf(file, " %" PRIu64, each / 1000);
            std::fputc('\n', file);
        }
        ns = {};
        frameStart = now;
    }
};

/// The process's stall clock; times nothing until the game thread opens a log.
inline StallClock stallClock;

/// Adds the time from construction to destruction to `kind` when on the game thread with a stall log open.
class StallTimer {
public:
    explicit StallTimer(StallKind kind) : kind(kind), timing(stallClock.isTiming()) {
        if (timing)
            start = std::chrono::steady_clock::now();
    }
    ~StallTimer() {
        if (timing)
            stallClock.add(kind, std::chrono::steady_clock::now() - start);
    }
    StallTimer(const StallTimer &) = delete;
    StallTimer &operator=(const StallTimer &) = delete;

private:
    StallKind kind;
    bool timing;
    std::chrono::steady_clock::time_point start{};
};
}
