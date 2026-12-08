// Runtime: the components game code runs on, and the game thread's entry.
#include "crash.h"
#include "log.h"
#include "runtime.h"
#include "present.h"
#include "game.h"
#include "gte.h"
#include "stall.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

namespace smt {
namespace {
Runtime *instance = nullptr;
constexpr u32 worldScreenMatrixAddress = 0x80111338;  // GsWSMATRIX: libgs's world to screen matrix

// GameLoop after the DrawSync of `frame`: writes VRAM to vram-N.bin (1024x512 little-endian 16-bit pixels, as Redux's
// tag dumps) at the frames listed and starts the GPU dump at its frame.
void endDraw(u32 frame) {
    Runtime &runtime = getRuntime();
    const std::vector<u32> &dumps = runtime.config.dumpFrames;
    if (std::find(dumps.begin(), dumps.end(), frame) != dumps.end()) {
        const std::string path = "vram-" + std::to_string(frame) + ".bin";
        writeVram(runtime.renderer, path);
        const VramRect &rect = runtime.renderer.displayState.rect;
        logInfo("frame %u: wrote %s, display %d,%d %dx%d", frame, path.c_str(), rect.x, rect.y, rect.w, rect.h);
        if (runtime.config.dumpScreen) {
            writeScreen(runtime.renderer, "screen-" + std::to_string(frame) + ".png");
            writeInBetweens(runtime.renderer, "screen-" + std::to_string(frame));
        }
        if (runtime.config.dumpWindow)
            writeWindow(runtime.renderer, runtime.config.display, runtime.config.dumpWindowWidth,
                runtime.config.dumpWindowHeight, "window-" + std::to_string(frame) + ".png", runtime.notice.get());
    }
    if (std::FILE *log = runtime.renderer.primitiveLog) {
        // libgs's world to screen matrix (GsWSMATRIX: 3x3 s16 in 4.12, then 3 s32), the view the frame drew with.
        const auto *view = static_cast<const u8 *>(runtime.memory.getPointer(findGameAddress(worldScreenMatrixAddress), 32));
        std::fprintf(log, "F %u", frame);
        for (u32 i = 0; i < 9; ++i)
            std::fprintf(log, " %d", static_cast<s16>(view[2 * i] | view[2 * i + 1] << 8));
        for (u32 i = 0; i < 3; ++i)
            std::fprintf(log, " %d", static_cast<s32>(view[20 + 4 * i] | view[21 + 4 * i] << 8 | view[22 + 4 * i] << 16 | view[23 + 4 * i] << 24));
        std::fputc('\n', log);
    }
    if (runtime.dumpWriter && !runtime.dumpWriter->recording && frame == runtime.config.writeDumpFrom)
        runtime.dumpWriter->begin(runtime.renderer);
}

// The view the frame's 3D is drawn with: GsWSMATRIX and the GTE's projection distance H.
void readWorldView(FrameView &view) {
    const auto *matrix = static_cast<const u8 *>(getRuntime().memory.getPointer(findGameAddress(worldScreenMatrixAddress), 32));
    bool any = false;
    for (u32 i = 0; i < 9; ++i) {
        const s16 value = static_cast<s16>(matrix[2 * i] | matrix[2 * i + 1] << 8);
        view.rotation[i] = value / 4096.0f;
        any |= value != 0;
    }
    for (u32 i = 0; i < 3; ++i)
        view.translation[i] = static_cast<float>(static_cast<s32>(matrix[20 + 4 * i] | matrix[21 + 4 * i] << 8 |
                                                                  matrix[22 + 4 * i] << 16 | matrix[23 + 4 * i] << 24));
    view.distance = static_cast<float>(getGte().getViewDistance());
    view.centreX = static_cast<float>(static_cast<s32>(getGte().readControl(24))) / 65536.0f;
    view.centreY = static_cast<float>(static_cast<s32>(getGte().readControl(25))) / 65536.0f;
    view.valid = any && view.distance > 0;
}

VblankPacing getVblankPacing(const Config &config) {
    if (config.timerVblanks)
        return VblankPacing::timer;
    return config.headless || config.uncapped ? VblankPacing::free : VblankPacing::audio;
}

// A headless run that writes no VRAM or screen needs no GPU device: the game reads no drawn pixels (StoreImage warns
// when it does).
GpuMode getGpuMode(const Config &config) {
    if (!config.headless)
        return GpuMode::window;
    const bool pictures = !config.dumpFrames.empty() || config.dumpMovie || !config.writeDump.empty();
    return pictures ? GpuMode::offscreen : GpuMode::none;
}

void writeDumpVsync(void *writer) { static_cast<GpuDumpWriter *>(writer)->writeVsync(); }

void beforePadUpdate() {
    Runtime &runtime = getRuntime();
    if (!runtime.config.crash.empty() && runtime.config.crash != "hang-window" && getGameRun().frames == 5)
        makeFault(runtime.config.crash);
}
}

Runtime::Runtime(const Config &config)
    : config(config), vblank(interruptMask, getVblankPacing(config)),
      gpu(getGpuMode(config)), cd(config.disc), card(config.card),
      saveState(config.card.empty() ? std::filesystem::path() : std::filesystem::path(config.card).parent_path() / saveStateFileName),
      autosave(config.card.empty() ? std::filesystem::path() : std::filesystem::path(config.card).parent_path() / autosaveFileName),
      audio(spu, vblank, config.headless || config.uncapped ? AudioMode::silent : AudioMode::device, config.dumpAudio,
          config.audio.outputDevice),
      renderer(memory, gpu, display, config.render) {
    autosave.loadAtBoot = config.loadAutosave;
    instance = this;
    currentSettings.config = config;
    vblank.addHandler(Pad::onVblank, &pad, HandlerKind::gameMemory);
    renderer.readView = readWorldView;
    if (!config.writeDump.empty()) {
        dumpWriter.emplace(config.writeDump);
        vblank.addHandler(writeDumpVsync, &*dumpWriter);
    }
    if (!config.dumpPrimitives.empty() && !(renderer.primitiveLog = std::fopen(config.dumpPrimitives.c_str(), "w")))
        logError("%s: cannot write %s", __func__, config.dumpPrimitives.c_str());
    if (!config.gpuLog.empty() && !(renderer.gpuLog = std::fopen(config.gpuLog.c_str(), "w")))
        logError("%s: cannot write %s", __func__, config.gpuLog.c_str());
}

Runtime::~Runtime() {
    if (renderer.primitiveLog)
        std::fclose(renderer.primitiveLog);
    if (renderer.gpuLog)
        std::fclose(renderer.gpuLog);
    instance = nullptr;
}

Runtime &getRuntime() {
    if (!instance) {
        logError("%s: no runtime", __func__);
        std::abort();
    }
    return *instance;
}

Spu &getSpu() { return getRuntime().spu; }

void runGame(Runtime &runtime, std::stop_token stop) {
    setThreadName("game");
    setCrashGameThread();
    GameRun &run = getGameRun();
    run = {};
    run.limit = runtime.config.frames;
    run.stop = stop;
    run.endDraw = endDraw;
    run.beforePadUpdate = beforePadUpdate;
    if (!runtime.config.stallLog.empty()) {
        if ((stallClock.file = std::fopen(runtime.config.stallLog.c_str(), "w"))) {
            stallClock.gameThread.store(std::this_thread::get_id(), std::memory_order_release);
            run.endFrame = [](u32 frame) { stallClock.writeFrame(frame); };
        } else
            logError("%s: cannot write %s", __func__, runtime.config.stallLog.c_str());
    }
    run.script = runtime.config.script;
    run.interruptMask = &runtime.interruptMask;
    // Static: game code takes the pointer as 32 bits, and ASan may put a local on a fake stack above 4 GiB.
    if (runtime.dumpWriter && runtime.config.writeDumpFrom == 0)
        runtime.dumpWriter->begin(runtime.renderer);
    runtime.cd.startLoading();
    static const u32 words[4] = {};
    findGameEntry("main")(words);
    runtime.renderer.waitForSubmitThread();
    if (stallClock.file) {
        stallClock.gameThread.store({}, std::memory_order_release);
        std::fclose(std::exchange(stallClock.file, nullptr));
    }
}

bool requestClose(Runtime &runtime) {
    if (runtime.quitAsked.exchange(true))
        return true;
    logInfo("%s: asking whether to quit", __func__);
    return false;
}
}

using namespace smt;

extern "C" void smtRequestClose(void) {
    if (requestClose(getRuntime()))
        getGameRun().ended = true;
}

extern "C" u32 smtIsQuitAsked(void) { return getRuntime().quitAsked.load(); }

/// The quit prompt's answer: YES ends the run, NO goes back to the game.
extern "C" void smtAnswerQuit(u32 quit) {
    logInfo("%s: %s", __func__, quit ? "quit" : "go on");
    if (quit)
        getGameRun().ended = true;
    getRuntime().quitAsked.store(false);
}
