#pragma once
#include "thread.h"
#include "types.h"
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace smt {
/// NTSC vblank rate of a 240-line display: GPU clock 53.693175 MHz / (3412.5 clocks per line * 263 lines), the line
/// length measured on SCPH-1001 and 5501 (PCSX-Redux psxcounters.cc).
inline constexpr double vblankRate = 53'693'175.0 / (3412.5 * 263.0);

/// What releases vblanks: the game's waits only (headless runs, deterministic), the host clock at vblankRate, or the
/// audio device, one vblank per allowVblank.
enum class VblankPacing : u8 { free, timer, audio };

/// A function run at each vblank, as a PS1 vblank interrupt callback.
using VblankHandler = void (*)(void *context);
/// What a handler touches: only its service's state, so it runs beside game code, or game memory, so it runs holding
/// the interrupt mask.
enum class HandlerKind : u8 { service, gameMemory };

/// Lines per NTSC field: VSync(1) counts these.
inline constexpr u32 linesPerVblank = 263;
/// libetc's vblank callback slots (VSyncCallbacks): 0 libds, 4 the game's VSyncCallback, 7 libmcrd.
inline constexpr u32 callbackSlots = 8;

/// The original's interrupt masking as one mutex: vblank handlers run holding it, game code holds it inside its
/// critical sections. Taking it again on the holding thread nests.
struct InterruptMask {
    /// Takes the mask for a handler; nests on the holding thread.
    void lock();
    void unlock();
    /// EnterCriticalSection: masks until exitCritical; nothing when the calling thread already holds the mask.
    void enterCritical();
    /// ExitCriticalSection: ends enterCritical's hold; nothing without one, as the PS1 call does not count.
    void exitCritical();
    /// The calling thread's holds, which a wait releases so that handlers can run, then takes again.
    struct Hold {
        u32 depth = 0;
        bool critical = false;
    };
    Hold release();
    void restore(Hold hold);

private:
    /// Takes the mutex, timing the wait when another thread holds it (--stall-log).
    void lockTimed();
    std::mutex mutex;
    std::atomic<std::thread::id> owner{};
    u32 depth = 0;          ///< lock calls not yet unlocked; owner only
    bool critical = false;  ///< enterCritical's hold; owner only
};

/// The vblank clock and libetc's vblank service. Its thread counts a vblank, runs the native handlers, then the game
/// callback slots 0-7 holding the interrupt mask, and wakes the waiters once they have run. Audio and timer vblanks
/// run beside game code; free ones only while the game thread waits for one, so headless runs are reproducible.
struct Vblank {
    Vblank(InterruptMask &mask, VblankPacing pacing);
    ~Vblank();
    Vblank(const Vblank &) = delete;
    Vblank &operator=(const Vblank &) = delete;
    /// Adds a handler; call before start.
    void addHandler(VblankHandler handler, void *context, HandlerKind kind = HandlerKind::service);
    /// Starts the vblank thread.
    void start();
    /// Ends the vblank thread and wakes the waiter; no handler runs after it returns.
    void stop();
    /// Waits until the handlers of vblank target have run. The calling thread's interrupt mask is released meanwhile.
    void waitForCount(u32 target);
    /// Vblanks so far, counted before their handlers run; any thread.
    u32 getCount() const { return count.load(std::memory_order_relaxed); }
    /// Vblank waits the game thread has finished; any thread.
    u64 getWaits() const { return waits.load(std::memory_order_relaxed); }
    /// libetc VSync on the game thread: mode < 0 returns the count, 1 the lines since the last wait, 0 waits for the
    /// next vblank, n > 1 waits until n vblanks passed since the last wait and at least one.
    /// @return the lines since the last wait, before waiting (16 bits)
    u32 vsync(s32 mode);
    /// Sets slot's game callback (a host function body, 0 for none). @return the one it replaces
    u32 setCallback(u32 slot, u32 function);
    /// Releases one more vblank under VblankPacing::audio; any thread, no lock.
    void allowVblank();

    struct Handler {
        VblankHandler function;
        void *context;
        HandlerKind kind;
    };
    InterruptMask &mask;  ///< held while the handlers and game callbacks run
    VblankPacing pacing;
    std::mutex mutex;                 ///< handled, target, waiting and stopping
    std::condition_variable changed;  ///< one of them changed
    std::vector<Handler> handlers;
    std::atomic<u32> count{0};
    std::atomic<u64> waits{0};
    u32 handled = 0;         ///< vblanks whose handlers have run
    u32 target = 0;          ///< handled count the waiting game thread wants
    bool waiting = false;    ///< the game thread waits in waitForCount; the vblank thread clears it at target
    bool stopping = false;
    std::atomic<u64> dropped = 0;  ///< timer vblanks skipped because the last one ran past the next
    std::atomic<u64> allowed = 0;  ///< vblanks allowVblank released
    u64 released = 0;        ///< vblanks run of those allowed; vblank thread only
    std::array<std::atomic<u32>, callbackSlots> callbacks{};  ///< game callbacks by slot, host bodies; 0 for none
    u32 lastWait = 0;        ///< the vblank the last VSync wait ended at (libetc's vsync_last); game thread only
    std::unique_ptr<GameThread> thread;    ///< runs game callbacks, so on a stack below 4 GiB

private:
    void run();
    void runHandlers();
};
}
