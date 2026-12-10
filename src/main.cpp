// Composition root of the native SMT1: builds the runtime, runs the game thread and, unless headless, the window on
// the process main thread, which presents the newest frame after each vblank.
#include "bug.h"
#include "card_dialog.h"
#include "console.h"
#include "dialog.h"
#include "log.h"
#include "requirements.h"
#include "crash.h"
#include "crash_screen.h"
#include "crash_upload.h"
#include "options.h"
#include "platform.h"
#include "play.h"
#include "rumble.h"
#include "game.h"
#include "setup.h"
#include "runtime.h"
#include "settings.h"
#include "thread.h"
#include "http.h"
#include "ui.h"
#include "update.h"
#include "version.h"
#include <SDL3/SDL.h>
#include <chrono>
#include <cstdio>
#include <algorithm>
#include <atomic>
#include <filesystem>
#include <format>
#include <thread>

using namespace smt;

/// The driver's rumble line (driver/hooks.h).
extern "C" void driver_rumble(const char *event, s32 level, s32 low, s32 high, s32 milliseconds);

namespace {
struct WindowPasses {
    std::atomic<u64> count = 0;
    SDL_ThreadID thread = SDL_GetCurrentThreadID();  ///< the window loop's
};

// Reports a hang when vblanks, the game thread's vblank waits or, with a window, the window loop's passes stop.
void watchHang(Runtime &runtime, WindowPasses *windowPasses) {
    const HangCounter counters[] = {
        {"vblank", [](void *vblank) -> u64 { return static_cast<Vblank *>(vblank)->getCount(); }, &runtime.vblank},
        {"game vblank wait", [](void *vblank) { return static_cast<Vblank *>(vblank)->getWaits(); }, &runtime.vblank},
        {"window loop pass", [](void *passes) { return static_cast<WindowPasses *>(passes)->count.load(); }, windowPasses},
    };
    startHangWatch(std::span(counters, windowPasses ? 3 : 2), runtime.config.hangSeconds);
}

// Counts a window loop pass for each event the main thread takes, also inside a platform's modal move or resize loop.
bool countWindowEvent(void *context, SDL_Event *) {
    WindowPasses &passes = *static_cast<WindowPasses *>(context);
    if (SDL_GetCurrentThreadID() == passes.thread)
        passes.count.fetch_add(1);
    return true;
}

void postVblank(void *context) { static_cast<Platform *>(context)->postEvent(PlatformEvent::vblank); }
void postFrame(void *context) { static_cast<Platform *>(context)->postEvent(PlatformEvent::frame); }

constexpr std::chrono::seconds settingsPollPeriod{1};

// A changed rumble setting pulses the pad at the new strength, or stops it when turned off.
void previewRumble(Platform &platform, const InputSettings &before, const InputSettings &after) {
    if (after.rumble == before.rumble && after.rumbleStrength == before.rumbleStrength)
        return;
    platform.rumble(after.rumble == Rumble::on ? makeRumblePreview(after.rumbleStrength) : RumbleRequest{});
}

// The settings file's modification time, or none when it is missing.
std::filesystem::file_time_type getSettingsTime(const std::string &path) {
    std::error_code error;
    const auto time = std::filesystem::last_write_time(path, error);
    return error ? std::filesystem::file_time_type() : time;
}

// Asks whether to restart into a downloaded release now; later, quitting installs it.
bool askRestart(const UpdateResult &update) {
    const std::string text = std::string(appName) + " " + update.readyVersion +
        " is downloaded. Restart now to update? Progress since your last save is lost.\nLater: it installs when you quit.";
    const HangWatchHold hold;
    const bool restart = runDialog({appName, text, {"Restart now", "Later"}, 1, {}, update.notes}) == 0;
    logInfo("%s: %s %s", __func__, update.readyVersion.c_str(), restart ? "restart now" : "later");
    return restart;
}

// Installs the staged release; with `relaunch` starts the new executable. @return whether it started
bool installUpdate(const UpdateFolder &folder, const std::filesystem::path &exe, std::span<char *const> args, bool relaunch) {
    const std::string version = getStagedVersion(folder);
    if (version.empty())
        return false;
    if (const std::string problem = installStagedUpdate(folder); !problem.empty()) {
        logError("%s: %s", __func__, problem.c_str());
        discardStagedUpdate(folder);
        return false;
    }
    logInfo("%s: %s installed", __func__, version.c_str());
    if (!relaunch)
        return false;
    if (const std::string problem = startProcess(exe, args); !problem.empty()) {
        logError("%s", problem.c_str());
        return false;
    }
    return true;
}

// Installs a staged release when main returns, after the runtime is gone, and relaunches when the player chose to.
struct InstallOnExit {
    const UpdateFolder &folder;
    const std::filesystem::path &exe;
    std::span<char *const> args;
    bool enabled;
    bool restart = false;
    ~InstallOnExit() {
        if (enabled)
            installUpdate(folder, exe, args, restart);
    }
};

// Runs the window until it closes or the game thread ends. A change of the settings file applies its settings, read
// again with the command line's args over them. @return whether the player chose to restart into a downloaded update
bool runWindow(Runtime &runtime, Platform &platform, std::span<char *const> args, UpdateCheck &updateCheck) {
    bool restart = false;
    runtime.vblank.addHandler(postVblank, &platform);
    runtime.display.onSetContext = &platform;
    runtime.display.onSet = postFrame;
    runtime.vblank.start();
    runtime.audio.start();
    WindowPasses windowPasses;
    if (!SDL_AddEventWatch(countWindowEvent, &windowPasses))
        failSdl("SDL_AddEventWatch");
    watchHang(runtime, &windowPasses);
    std::stop_source stop;
    GameThread game([&] {
        runGame(runtime, stop.get_token());
        platform.postEvent(PlatformEvent::gameEnded);
    });
    Screen screen;
    Config settings = runtime.config;
    auto settingsTime = getSettingsTime(settings.settingsFile);
    auto nextPoll = std::chrono::steady_clock::now() + settingsPollPeriod;
    std::FILE *frameLog = nullptr;
    u64 presents = 0;
    std::string shownNotice;
    bool redraw = true;
    if (!settings.frameLog.empty() && !(frameLog = std::fopen(settings.frameLog.c_str(), "w")))
        logError("%s: cannot write %s", __func__, settings.frameLog.c_str());
    runtime.display.refreshRate.store(platform.refreshRate);
    runtime.display.fpsCap.store(platform.fpsCapRate);
    runtime.display.vrrMinimum.store(platform.vrrRange.minimum);
    runtime.display.vsync.store(platform.vsync);
    runtime.display.mailbox.store(platform.mailbox);
    for (;;) {
        // Images between game frames wake the loop when they are due. With frame interpolation the window presents at
        // every slot of the FPS cap or refresh rate, the last image again where nothing new is due.
        const bool steady = settings.render.frameInterpolation;
        platform.setFramesInFlight(steady ? 1 : 2);
        const std::optional<std::chrono::steady_clock::time_point> due = runtime.display.getNextDue(steady);
        const WindowEvents events = platform.waitEvents(due);
        windowPasses.count.fetch_add(1);
        reportNullAccesses();
        if (settings.crash == "hang-window" && runtime.vblank.getWaits() >= 10)
            makeFault(settings.crash);
        runtime.display.refreshRate.store(platform.refreshRate);
        runtime.display.fpsCap.store(platform.fpsCapRate);
        runtime.display.vrrMinimum.store(platform.vrrRange.minimum);
        runtime.display.vsync.store(platform.vsync);
        runtime.display.mailbox.store(platform.mailbox);
        if (runtime.gpu.lost) {
            runtime.gpu.recreate();
            screen = {};
            redraw = true;
        }
        if (const std::string notice = runtime.card.takeNotice(); !notice.empty())
            showCardNotice(notice);
        if (const std::string notice = runtime.saveState.takeNotice(); !notice.empty())
            showCardNotice(notice);
        if (const std::string notice = runtime.autosave.takeNotice(); !notice.empty())
            showCardNotice(notice);
        if (events.gameEnded || (events.closeRequested && requestClose(runtime)))
            break;
        if (const auto update = updateCheck.takeReady(); update && askRestart(*update)) {
            restart = true;
            break;
        }
        if (events.toggleScreenMode)
            toggleScreenMode(runtime);
        if (events.stateRequest != StateRequest::none)
            runtime.stateRequest.store(events.stateRequest);
        if (events.focusChanged)
            runtime.audio.applySettings(settings.audio, platform.focused);
        if (const auto request = runtime.pad.takeRumble())
            platform.rumble(*request);
        if (runtime.currentSettings.menuChanged.exchange(false)) {
            Config changed;
            {
                std::lock_guard lock(runtime.currentSettings.lock);
                changed = runtime.currentSettings.config;
            }
            previewRumble(platform, settings.input, changed.input);
            settings = changed;
            platform.applySettings(settings);
            redraw = true;
            runtime.renderer.requestSettings(settings.render);
            runtime.audio.applySettings(settings.audio, platform.focused);
        }
        if (const auto now = std::chrono::steady_clock::now(); now >= nextPoll) {
            nextPoll = now + settingsPollPeriod;
            // A display that comes back after a hotplug can report its refresh rate after its last event.
            platform.updateRefreshRate();
            const auto time = settings.settingsFile.empty() ? settingsTime : getSettingsTime(settings.settingsFile);
            if (time != settingsTime) {
                settingsTime = time;
                std::unique_lock lock(runtime.currentSettings.lock);
                // The options screen's own write holds what it already applied.
                const bool written = time == runtime.currentSettings.written;
                lock.unlock();
                const auto changed = written ? std::nullopt : Config::parse(args);
                if (changed && changed->settingsError.empty()) {
                    lock.lock();
                    runtime.currentSettings.config = *changed;
                    lock.unlock();
                    previewRumble(platform, settings.input, changed->input);
                    settings = *changed;
                    logInfo("settings: %s changed, applied", settings.settingsFile.c_str());
                    platform.applySettings(settings);
                    redraw = true;
                    runtime.renderer.requestSettings(settings.render);
                    runtime.audio.applySettings(settings.audio, platform.focused);
                    applyBugSettings(settings.play);
                    applyPlaySettings(settings.play);
                    applyOverscanCrop(settings.display.overscanCrop);
                    applyRumbleSettings(settings.input);
                }
            }
        }
        if (events.redraw || events.toggleScreenMode) {
            redraw = true;
            // The window's height or display may have changed, so render auto settings resolve again.
            if (events.displayChanged)
                runtime.renderer.requestSettings(settings.render);
        }
        if (!events.vblank && !events.frame && !events.due)
            continue;
        // Presents an image not shown yet (the game's next frame), a changed notice or a window that needs it. With
        // slots, in every slot.
        // A slot's image is picked once the swapchain has room, so it is the one nearest when it is shown.
        std::string notice = runtime.notice.get();
        auto now = std::chrono::steady_clock::now();
        const auto slot = now;
        // Below the VRR minimum the image shown last is presented again between slots or frames.
        const bool repeat = notice == shownNotice && !redraw && platform.canRepeat();
        if (steady && due && !runtime.display.takeSlot(now)) {
            if (!runtime.display.takeRepeat(now) || !repeat)
                continue;
            platform.repeat();
        } else if (steady && due) {
            if (platform.acquire()) {
                now = std::chrono::steady_clock::now();
                runtime.display.endSlot(now);
            }
            // A slot with nothing new draws the picture again instead of copying it, so the GPU clock stays up for
            // the next new image.
            runtime.display.takeScreen(screen, now);
            runtime.renderer.drawHeldImage(screen);
            platform.present(screen, notice, true);
            // The next slot's image and picture are drawn now, so the GPU draws them while this one waits for its
            // refresh, and has two slots for them.
            if (Screen ahead; runtime.display.getNextImage(ahead)) {
                runtime.renderer.drawHeldImage(ahead);
                platform.prepare(ahead, notice);
            }
            runtime.display.endPresent();
        } else if (runtime.display.takeScreen(screen, now) || notice != shownNotice || redraw) {
            runtime.renderer.drawHeldImage(screen);
            const bool repeats = runtime.display.countRepeats(runtime.display.getFramePeriod()) > 1;
            platform.present(screen, notice, steady || repeats);
            runtime.display.startRepeats(now);
        } else if (runtime.display.takeRepeat(now) && repeat)
            platform.repeat();
        else
            continue;
        redraw = false;
        shownNotice = std::move(notice);
        if (frameLog) {
            const auto getNs = [](std::chrono::steady_clock::time_point time) {
                return static_cast<long long>(std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count());
            };
            std::fprintf(frameLog, "%lld %u %lld %lld %.3f %lld %.3f %llu %.2f\n", getNs(std::chrono::steady_clock::now()),
                runtime.vblank.getCount(), getNs(slot), getNs(runtime.display.getShownDue()),
                runtime.display.getShownPosition(), getNs(now), runtime.display.getSlotScale(),
                static_cast<unsigned long long>(runtime.display.getShownSerial()),
                std::chrono::duration<double, std::milli>(runtime.display.getDelay()).count());
        }
        if (std::FILE *log = runtime.renderer.gpuLog) {
            std::lock_guard hold(runtime.gpu.commandMutex);
            writeGpuLog(log, "P", runtime.gpu.counts.read(), runtime.renderer.gpuLogged);
        }
        // Flushed often, so a benchmark that ends the process keeps the log.
        if (frameLog && ++presents % 64 == 0)
            std::fflush(frameLog);
    }
    if (frameLog)
        std::fclose(frameLog);
    stop.request_stop();
    stopHangWatch();
    SDL_RemoveEventWatch(countWindowEvent, &windowPasses);
    // The game ends at its next frame, and its waits for a vblank count (a movie's sectors) need the vblanks until then.
    game.join();
    runtime.vblank.stop();
    reportNullAccesses();
    return restart;
}

// Plays the GPU dump of --play-dump into a renderer of its own: VRAM to vram-V.bin after the vsyncs --dump-frame
// lists, and with --play-until to vram-command-N.bin after command N (and the dump through it to --cut-dump).
int playDump(const Config &config) {
    Memory memory;
    Gpu gpu(GpuMode::offscreen);
    Display display;
    Renderer renderer(memory, gpu, display, config.render);
    GpuDumpPlayer player(renderer);
    player.stopAfter = config.playUntil;
    std::string error;
    if (!player.open(config.playDump, error)) {
        logError("%s", error.c_str());
        return 1;
    }
    for (GpuDumpPlayer::Step step; (step = player.play()) != GpuDumpPlayer::Step::end;) {
        if (step == GpuDumpPlayer::Step::stopped) {
            const std::string path = "vram-command-" + std::to_string(player.commands) + ".bin";
            writeVram(renderer, path);
            std::string words;
            for (const u32 word : player.getLastCommand().first(std::min<std::size_t>(player.getLastCommand().size(), 16)))
                words += " " + std::format("{:08x}", word);
            logInfo("play: stopped after command %llu at vsync %llu, file word %llu:%s; wrote %s",
                static_cast<unsigned long long>(player.commands), static_cast<unsigned long long>(player.vsyncs + 1),
                static_cast<unsigned long long>(player.cutEnd), words.c_str(), path.c_str());
            if (!config.cutDump.empty()) {
                const std::vector<u32> cut = player.getCut();
                FILE *file = std::fopen(config.cutDump.c_str(), "wb");
                if (!file || std::fwrite(cut.data(), sizeof(u32), cut.size(), file) != cut.size()) {
                    logError("%s: can't write %s", __func__, config.cutDump.c_str());
                    return 1;
                }
                std::fclose(file);
            }
            break;
        }
        const u32 vsync = static_cast<u32>(player.vsyncs);
        if (std::find(config.dumpFrames.begin(), config.dumpFrames.end(), vsync) != config.dumpFrames.end()) {
            writeVram(renderer, "vram-" + std::to_string(vsync) + ".bin");
            if (config.dumpScreen)
                writeScreen(renderer, "screen-" + std::to_string(vsync) + ".png");
            if (config.dumpWindow)
                writeWindow(renderer, config.display, config.dumpWindowWidth, config.dumpWindowHeight,
                    "window-" + std::to_string(vsync) + ".png");
            logInfo("play: vsync %u ends after command %llu", vsync, static_cast<unsigned long long>(player.commands));
        }
    }
    logInfo("play: %llu vsyncs, %llu commands, %llu skipped", static_cast<unsigned long long>(player.vsyncs),
        static_cast<unsigned long long>(player.commands), static_cast<unsigned long long>(player.skipped));
    return 0;
}
}

int main(int argc, char **argv) {
    const std::span<char *const> args{argv, static_cast<std::size_t>(argc)};
    attachConsole(false);
    auto config = Config::parse(args);
    if (config)
        attachConsole(config->debug.console);
    if (!config) {
        logError("%s", Config::usage);
        return 2;
    }
    setHiddenUiWindows(config->hiddenWindows);
    if (!config->crashScreen.empty())
        return runCrashScreen(*config, args);
    std::string error;
    if (!config->logDir.empty())
        openLog(config->logDir, error);
    const bool player = !config->headless && config->script.empty();
    installCrashHandlers(config->logDir, player, config->userName,
        config->appImage ? config->appImageFile : getExePath().string(), args);
    setStartupErrorDialog(showErrorDialog);
    enableDialogs(player);
    setDialogAnswer(config->dialogAnswer);
    logInfo("%s %s", appName, smtVersion);
    if (!config->migrated.empty())
        logInfo("migrateOldData: %s", config->migrated.c_str());
    if (!error.empty())
        failStartup(error);
    if (const std::string problem = checkOsVersion(getOsVersion()); !problem.empty())
        failStartup(problem);
    if (!config->writeSettings.empty()) {
        const std::string problem = writeSettingsFile(config->writeSettings, Config());
        if (!problem.empty())
            logError("%s", problem.c_str());
        return problem.empty() ? 0 : 1;
    }
    if (!config->playDump.empty())
        return playDump(*config);
    const std::filesystem::path exe = getExePath();
    const UpdateFolder updates{exe.parent_path()};
    if (!config->headless) {
        cleanUpdateFolder(updates);
        if (installUpdate(updates, exe, args, true))
            return 0;
    }
    if (publicRelease && !config->headless && !config->settingsFile.empty() && !config->onlineAsked) {
        const auto choices = runOnlineScreen(config->online);
        if (!choices)
            return 1;
        config->online = *choices;
        if (const std::string problem = saveOnlineChoices(config->settingsFile, *choices); !problem.empty())
            logWarning("%s", problem.c_str());
    }
    if (publicRelease && config->online.crashReports)
        startCrashUpload(config->logDir);
    if (const std::string problem = prepareDisc(*config); !problem.empty()) {
        if (config->headless)
            failStartup(problem);
        if (!runSetupScreen(*config, problem))
            return 1;
    }
    if (const std::string problem = setTextLanguage(config->disc, config->language.text); !problem.empty())
        failStartup(problem);
    if (const std::string problem = fillGameData(config->disc, smtEnglishText); !problem.empty())
        failStartup(problem);
    if (!config->dumpData.empty()) {
        const std::string problem = writeGameData(config->dumpData);
        if (!problem.empty())
            logError("%s", problem.c_str());
        return problem.empty() ? 0 : 1;
    }
    setCrashInfo("headless", config->headless ? "yes" : "no");
    setCrashInfo("disc", config->disc);
    setCrashInfo("card", config->card.empty() ? "none" : config->card);
    applyBugSettings(config->play);
    applyPlaySettings(config->play);
    applyOverscanCrop(config->display.overscanCrop);
    setFixedVersion(config->headless);
    applyRumbleSettings(config->input);
    InstallOnExit installOnExit{updates, exe, args, !config->headless};
    Runtime runtime(*config);
    if (!config->script.empty())
        runtime.pad.onRumble = [](const RumbleRequest &request) {
            driver_rumble(getRumbleEventName(request.event).data(), static_cast<s32>(request.level), request.low,
                request.high, static_cast<s32>(request.milliseconds));
        };
    runtime.audio.applySettings(config->audio, true);
    setCrashVblankSource([](void *vblank) -> u64 { return static_cast<Vblank *>(vblank)->getCount(); }, &runtime.vblank);
    bool restart = false;
    if (config->headless) {
        runtime.display.fpsCap.store(config->display.fpsCap);
        runtime.vblank.start();
        watchHang(runtime, nullptr);
        const auto start = std::chrono::steady_clock::now();
        GameThread game([&] { runGame(runtime, {}); });
        game.join();
        stopHangWatch();
        const std::chrono::duration<double, std::milli> elapsed = std::chrono::steady_clock::now() - start;
        const u32 frames = getGameRun().frames;
        logInfo("headless: %.3f ms per frame", frames ? elapsed.count() / frames : 0.0);
        runtime.vblank.stop();
    } else {
        setCrashInfo("gpu", SDL_GetGPUDeviceDriver(runtime.gpu.device));
        if (runtime.card.isDamaged())
            showCardProblem(runtime.card);
        if (const std::string problem = createSettingsFile(config->settingsFile); !problem.empty())
            logWarning("%s", problem.c_str());
        Platform platform(runtime.gpu, runtime.pad, runtime.display, *config);
        platform.onAudioLost = [&] { runtime.audio.handleDeviceLost(); };
        // The window now knows its pixel height and aspect, so render auto settings resolve.
        runtime.renderer.requestSettings(runtime.config.render);
        UpdateCheck updateCheck;
        if (!config->updateSource.empty())
            updateCheck.start(updates, smtVersion, getFolderSource(config->updateSource), fetchFile, config->updateKey);
        else if (publicRelease && config->online.autoUpdate && isReleaseVersion(smtVersion))
            updateCheck.start(updates, smtVersion, getGitHubSource(), fetchHttp, releasePublicKey);
        restart = runWindow(runtime, platform, args, updateCheck);
        updateCheck.stop();
    }
    logInfo("frames %u, vblanks %u, dropped %llu", getGameRun().frames, runtime.vblank.getCount(),
        static_cast<unsigned long long>(runtime.vblank.dropped));
    logInfo("audio: %llu periods mixed, %llu underruns, largest request %lld bytes, longest request gap %lld ms",
        static_cast<unsigned long long>(runtime.audio.mixed.load()),
        static_cast<unsigned long long>(runtime.audio.underruns.load()),
        static_cast<long long>(runtime.audio.largestRequest.load()),
        static_cast<long long>(runtime.audio.longestRequestGap.load() / 1'000'000));
    const Renderer &renderer = runtime.renderer;
    logInfo("renderer: %llu lists, %llu primitives, %llu culled, %llu refreshes, %llu readbacks, %llu presents, %llu images between frames, %llu submits skipped",
        static_cast<unsigned long long>(renderer.drawnLists), static_cast<unsigned long long>(renderer.primitives),
        static_cast<unsigned long long>(renderer.culled), static_cast<unsigned long long>(renderer.refreshes),
        static_cast<unsigned long long>(renderer.readbacks), static_cast<unsigned long long>(renderer.presents),
        static_cast<unsigned long long>(renderer.inBetweensDrawn),
        static_cast<unsigned long long>(renderer.skippedSubmits));
    logInfo("renderer: %llu polygon vertices, %llu from the GTE, %llu polygons filtered",
        static_cast<unsigned long long>(renderer.points), static_cast<unsigned long long>(renderer.gtePoints),
        static_cast<unsigned long long>(renderer.filteredPrimitives));
    const GpuCountValues counts = runtime.gpu.counts.read();
    const auto getDraws = [&](GpuUse use) { return static_cast<unsigned long long>(counts.draws[static_cast<u32>(use)]); };
    logInfo("gpu: draws %llu vram, %llu wide, %llu between frames, %llu screen, %llu resample, %llu present, %llu crt; "
            "%llu pipeline binds, %llu texture binds, %llu uploads (%llu bytes), %llu copies, %llu passes, %llu submits",
        getDraws(GpuUse::vram), getDraws(GpuUse::wide), getDraws(GpuUse::inBetween), getDraws(GpuUse::screen),
        getDraws(GpuUse::resample), getDraws(GpuUse::present), getDraws(GpuUse::crt),
        static_cast<unsigned long long>(counts.pipelineBinds), static_cast<unsigned long long>(counts.textureBinds),
        static_cast<unsigned long long>(counts.uploads), static_cast<unsigned long long>(counts.uploadBytes),
        static_cast<unsigned long long>(counts.copies), static_cast<unsigned long long>(counts.renderPasses),
        static_cast<unsigned long long>(counts.submits));
    installOnExit.restart = restart;
    stopCrashUpload();
    return 0;
}
