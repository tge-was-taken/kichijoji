#pragma once
#include "audio.h"
#include "card.h"
#include "cd.h"
#include "config.h"
#include "display.h"
#include "gpu.h"
#include "gpudump.h"
#include "memory.h"
#include "pad.h"
#include "renderer.h"
#include "snapshot.h"
#include "spu.h"
#include "save_state.h"
#include "autosave.h"
#include "vblank.h"
#include <atomic>
#include <filesystem>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>

namespace smt {
/// The settings in effect, which the settings file (window thread) and the options screen (game thread) change.
struct CurrentSettings {
    std::mutex lock;
    Config config;
    /// The options screen changed config; the window thread applies the window's and audio's part and clears it.
    std::atomic<bool> menuChanged = false;
    /// The options screen's last write of the settings file, which the window thread's file watch skips.
    std::filesystem::file_time_type written;
};

/// The components game code runs on, built once by the composition root in main.cpp.
struct Runtime {
    explicit Runtime(const Config &config);
    ~Runtime();
    Runtime(const Runtime &) = delete;
    Runtime &operator=(const Runtime &) = delete;
    Config config;
    CurrentSettings currentSettings;
    /// The original's interrupt masking: held by the vblank handlers and by game code in its critical sections.
    InterruptMask interruptMask;
    Memory memory;
    Vblank vblank;
    Display display;
    Gpu gpu;
    Cd cd;
    Pad pad;
    Card card;
    /// Save states: the slot beside the card (none without a card).
    SaveStateSlot saveState;
    /// play.autosave: the file beside the card (none without a card).
    AutosaveSlot autosave;
    /// A save state hotkey's request, taken at the next GameLoop frame start.
    std::atomic<StateRequest> stateRequest{StateRequest::none};
    /// A window close asks in the game whether to quit (GameLoop's quit prompt); cleared by the answer.
    std::atomic<bool> quitAsked = false;
    /// The save state result shown over the picture.
    ScreenNotice notice;
    SaveStateCounts stateCounts;
    Spu spu;
    Audio audio;
    Renderer renderer;
    /// Retry battle: the state at the start of the running battle.
    GameSnapshot battleSnapshot;
    /// The GPU dump being written (--write-dump), absent without one.
    std::optional<GpuDumpWriter> dumpWriter;
};



/// The process's runtime; aborts before the composition root has built it.
Runtime &getRuntime();

/// A window close or the driver's close item: the first asks in the game, one while it asks quits.
/// @return true when the run should end now
bool requestClose(Runtime &runtime);

/// Runs the game's main on the calling thread until it returns: GameLoop ends after config.frames frames or when stop
/// is requested.
void runGame(Runtime &runtime, std::stop_token stop);
}
