#include "platform.h"
#include "log.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <thread>

namespace smt {
namespace {
// Without V-Sync the vblank clock paces the game, so the present shows the newest frame without waiting for the monitor.
constexpr SDL_GPUPresentMode immediatePresentModes[] = {SDL_GPU_PRESENTMODE_MAILBOX, SDL_GPU_PRESENTMODE_IMMEDIATE};
// The pad button of each binding row, in the order of InputSettings.
constexpr u16 boundButtons[boundButtonCount] = {padUp, padDown, padLeft, padRight, padCross, padCircle, padTriangle,
    padSquare, padL1, padR1, padL2, padR2, padStart, padSelect};
constexpr u16 allButtons = 0xFFFF;
constexpr s32 stickRange = 32767;
constexpr s32 percent = 100;
// A bound axis (a trigger) presses its button past half its travel.
constexpr s16 axisPressThreshold = 16000;

// A gamepad button or axis name; invalid values for an unknown one.
GamepadInput parseGamepadInput(std::string_view name) {
    const std::string text(name);
    GamepadInput input{SDL_GetGamepadButtonFromString(text.c_str()), SDL_GAMEPAD_AXIS_INVALID};
    if (input.button == SDL_GAMEPAD_BUTTON_INVALID)
        input.axis = SDL_GetGamepadAxisFromString(text.c_str());
    return input;
}

bool isValid(const GamepadInput &input) {
    return input.button != SDL_GAMEPAD_BUTTON_INVALID || input.axis != SDL_GAMEPAD_AXIS_INVALID;
}

// "hold+press"; an empty or malformed name is none.
GamepadCombo parseGamepadCombo(const std::string &name) {
    const size_t plus = name.find('+');
    if (name.empty())
        return {};
    GamepadCombo combo;
    if (plus != std::string::npos) {
        combo.hold = parseGamepadInput(std::string_view(name).substr(0, plus));
        combo.press = parseGamepadInput(std::string_view(name).substr(plus + 1));
    }
    if (!isValid(combo.hold) || !isValid(combo.press)) {
        logWarning("%s: %s is not two gamepad button names joined by +", __func__, name.c_str());
        return {};
    }
    return combo;
}

bool isHeld(SDL_Gamepad *gamepad, const GamepadInput &input) {
    if (input.button != SDL_GAMEPAD_BUTTON_INVALID)
        return SDL_GetGamepadButton(gamepad, static_cast<SDL_GamepadButton>(input.button));
    return input.axis != SDL_GAMEPAD_AXIS_INVALID &&
        SDL_GetGamepadAxis(gamepad, static_cast<SDL_GamepadAxis>(input.axis)) > axisPressThreshold;
}

InputMap makeInputMap(const InputSettings &input) {
    InputMap map;
    for (u32 i = 0; i < boundButtonCount; i++) {
        u16 button = boundButtons[i];
        if (input.confirm == ConfirmButton::cross && (button == padCross || button == padCircle))
            button = button == padCross ? padCircle : padCross;
        map.buttons[i] = button;
        const std::string &keyName = input.keys[i], &padName = input.gamepadButtons[i];
        map.keys[i] = keyName.empty() ? SDLK_UNKNOWN : SDL_GetKeyFromName(keyName.c_str());
        if (!keyName.empty() && map.keys[i] == SDLK_UNKNOWN)
            logWarning("%s: unknown key name %s", __func__, keyName.c_str());
        map.gamepadButtons[i] = padName.empty() ? SDL_GAMEPAD_BUTTON_INVALID : SDL_GetGamepadButtonFromString(padName.c_str());
        map.gamepadAxes[i] = SDL_GAMEPAD_AXIS_INVALID;
        if (!padName.empty() && map.gamepadButtons[i] == SDL_GAMEPAD_BUTTON_INVALID) {
            map.gamepadAxes[i] = SDL_GetGamepadAxisFromString(padName.c_str());
            if (map.gamepadAxes[i] == SDL_GAMEPAD_AXIS_INVALID)
                logWarning("%s: unknown gamepad button name %s", __func__, padName.c_str());
        }
    }
    map.stickAsDpad = input.stickAsDpad;
    map.deadZone = static_cast<s16>(stickRange * static_cast<s32>(input.deadZone) / percent);
    for (u32 i = 0; i < hotkeyCount; i++) {
        const std::string &keyName = input.hotkeyKeys[i];
        map.hotkeyKeys[i] = keyName.empty() ? SDLK_UNKNOWN : SDL_GetKeyFromName(keyName.c_str());
        if (!keyName.empty() && map.hotkeyKeys[i] == SDLK_UNKNOWN)
            logWarning("%s: unknown key name %s", __func__, keyName.c_str());
        map.hotkeyCombos[i] = parseGamepadCombo(input.hotkeyGamepad[i]);
    }
    return map;
}

StateRequest getHotkeyRequest(u32 hotkey) {
    return static_cast<Hotkey>(hotkey) == Hotkey::saveState ? StateRequest::save : StateRequest::load;
}

// The pad buttons a combo's press input holds back while its hold input is held, so Select+L2 does not press L2.
u16 getHotkeyMask(const InputMap &map, SDL_Gamepad *gamepad) {
    u16 masked = 0;
    for (const GamepadCombo &combo : map.hotkeyCombos) {
        if (!isValid(combo.press) || !isHeld(gamepad, combo.hold))
            continue;
        for (u32 i = 0; i < boundButtonCount; i++)
            if ((combo.press.button != SDL_GAMEPAD_BUTTON_INVALID && map.gamepadButtons[i] == combo.press.button) ||
                (combo.press.axis != SDL_GAMEPAD_AXIS_INVALID && map.gamepadAxes[i] == combo.press.axis))
                masked |= map.buttons[i];
    }
    return masked;
}

// The pad buttons a key presses, 0 for none.
u16 getKeyButtons(const InputMap &map, SDL_Keycode key) {
    u16 held = 0;
    for (u32 i = 0; i < boundButtonCount; i++)
        if (key != SDLK_UNKNOWN && map.keys[i] == key)
            held |= map.buttons[i];
    return held;
}

// The pad buttons a gamepad button presses, 0 for none.
u16 getGamepadButtons(const InputMap &map, SDL_GamepadButton button) {
    u16 held = 0;
    for (u32 i = 0; i < boundButtonCount; i++)
        if (map.gamepadButtons[i] == button)
            held |= map.buttons[i];
    return held;
}

// The buttons the left stick and the bound axes hold.
u16 getAxisButtons(const InputMap &map, SDL_Gamepad *gamepad) {
    const auto axis = [&](SDL_GamepadAxis a) { return SDL_GetGamepadAxis(gamepad, a); };
    u16 held = 0;
    if (map.stickAsDpad) {
        if (axis(SDL_GAMEPAD_AXIS_LEFTX) < -map.deadZone) held |= padLeft;
        if (axis(SDL_GAMEPAD_AXIS_LEFTX) > map.deadZone) held |= padRight;
        if (axis(SDL_GAMEPAD_AXIS_LEFTY) < -map.deadZone) held |= padUp;
        if (axis(SDL_GAMEPAD_AXIS_LEFTY) > map.deadZone) held |= padDown;
    }
    for (u32 i = 0; i < boundButtonCount; i++)
        if (map.gamepadAxes[i] != SDL_GAMEPAD_AXIS_INVALID &&
            axis(static_cast<SDL_GamepadAxis>(map.gamepadAxes[i])) > axisPressThreshold)
            held |= map.buttons[i];
    return held;
}

void setScreenMode(SDL_Window *window, ScreenMode mode) {
    mode = resolveScreenMode(mode, false);
    if (mode == ScreenMode::windowed) {
        // Waits for the compositor, so the window's maximized state is known when it is sized next.
        if (!SDL_SetWindowFullscreen(window, false) || !SDL_SyncWindow(window))
            logWarning("%s: SDL_SetWindowFullscreen: %s", __func__, SDL_GetError());
        return;
    }
    SDL_DisplayMode exclusive{};
    const SDL_DisplayMode *fullscreenMode = nullptr;  // null: borderless at the desktop resolution
    if (mode == ScreenMode::fullscreen) {
        const SDL_DisplayID displayId = SDL_GetDisplayForWindow(window);
        const SDL_DisplayMode *desktop = SDL_GetDesktopDisplayMode(displayId);
        // The mode with the desktop's pixels: on a scaled Wayland display the desktop mode's own size is in points,
        // and SDL would draw the window at that size and stretch it.
        if (desktop && SDL_GetClosestFullscreenDisplayMode(displayId,
                           static_cast<s32>(std::lround(static_cast<float>(desktop->w) * desktop->pixel_density)),
                           static_cast<s32>(std::lround(static_cast<float>(desktop->h) * desktop->pixel_density)),
                           desktop->refresh_rate, false, &exclusive))
            fullscreenMode = &exclusive;
        else
            logWarning("%s: no exclusive mode (%s), using borderless", __func__, SDL_GetError());
    }
    if (!SDL_SetWindowFullscreenMode(window, fullscreenMode) || !SDL_SetWindowFullscreen(window, true))
        logWarning("%s: %s", __func__, SDL_GetError());
}

// With V-Sync, mailbox first: a late image misses only its own refresh and the next one replaces a waiting image, where
// FIFO holds the presents behind it. Sets platform.vsync (slots are whole refreshes) and platform.mailbox.
void setPresentMode(Platform &platform, bool vsync) {
    std::span<const SDL_GPUPresentMode> modes = immediatePresentModes;
    constexpr SDL_GPUPresentMode vsyncModes[] = {SDL_GPU_PRESENTMODE_MAILBOX, SDL_GPU_PRESENTMODE_VSYNC};
    if (vsync)
        modes = vsyncModes;
    platform.vsync = true;
    platform.mailbox = false;
    for (const SDL_GPUPresentMode presentMode : modes)
        if (SDL_WindowSupportsGPUPresentMode(platform.gpu.device, platform.window, presentMode)) {
            if (!SDL_SetGPUSwapchainParameters(
                    platform.gpu.device, platform.window, SDL_GPU_SWAPCHAINCOMPOSITION_SDR, presentMode))
                failSdl("SDL_SetGPUSwapchainParameters");
            platform.vsync = vsync || presentMode == SDL_GPU_PRESENTMODE_VSYNC;
            platform.mailbox = vsync && presentMode == SDL_GPU_PRESENTMODE_MAILBOX;
            constexpr const char *names[] = {"V-Sync (FIFO)", "immediate", "mailbox"};
            logInfo("%s: %s", __func__, names[presentMode]);
            return;
        }
}
}

namespace {
// The refresh rates of the display's modes, for the log.
std::string listModeRates(SDL_DisplayID displayId) {
    std::vector<s32> rates;
    s32 count = 0;
    if (SDL_DisplayMode **modes = SDL_GetFullscreenDisplayModes(displayId, &count)) {
        for (s32 i = 0; i < count; ++i)
            rates.push_back(static_cast<s32>(std::lround(modes[i]->refresh_rate)));
        SDL_free(modes);
    }
    std::ranges::sort(rates, std::greater{});
    rates.erase(std::unique(rates.begin(), rates.end()), rates.end());
    std::string text;
    for (const s32 rate : rates)
        text += (text.empty() ? "" : " ") + std::to_string(rate);
    return text.empty() ? "none" : text;
}

// The VRR range of the window's display from its EDID; else the assumed minimum, as a display without VRR still shows
// repeated images.
RefreshRange readVrrRange(SDL_Window *window, SDL_DisplayID displayId) {
    const char *name = SDL_GetDisplayName(displayId);
    const std::string displayName = name ? name : "";
    void *nativeWindow = SDL_GetPointerProperty(SDL_GetWindowProperties(window), SDL_PROP_WINDOW_WIN32_HWND_POINTER, nullptr);
    std::string source;
    const std::vector<u8> edid = readMonitorEdid(nativeWindow, displayName, source);
    const std::optional<RefreshRange> range = parseEdidRange(edid);
    logInfo("%s: display \"%s\", mode refresh rates (Hz): %s", __func__, displayName.c_str(), listModeRates(displayId).c_str());
    if (range) {
        logInfo("%s: VRR range %.0f-%.0f Hz from the EDID (%s)", __func__, range->minimum, range->maximum, source.c_str());
        return *range;
    }
    logInfo("%s: no VRR range found (%s%s); assuming a %.0f Hz minimum", __func__, source.c_str(),
        edid.empty() ? "" : ", none in its EDID", assumedVrrMinimum);
    return {assumedVrrMinimum, 0};
}

// The application icon (res/icon); a failure leaves the default icon.
constexpr unsigned char iconPng[] = {
#embed "kichijoji.png"
};

// The aspect ratio of the display's desktop mode (its usable area's when SDL has no mode): render.widescreen auto
// matches it.
double getDisplayAspect(SDL_DisplayID displayId) {
    if (const SDL_DisplayMode *mode = SDL_GetDesktopDisplayMode(displayId); mode && mode->w > 0 && mode->h > 0)
        return static_cast<double>(mode->w) / static_cast<double>(mode->h);
    SDL_Rect usable{};
    if (SDL_GetDisplayUsableBounds(displayId, &usable) && usable.w > 0 && usable.h > 0)
        return static_cast<double>(usable.w) / static_cast<double>(usable.h);
    return 4.0 / 3.0;
}

// The windowed size in window units: the picture after the overscan crop at display.scale in pixels, so an integer
// scale fills it too. Scale auto is the largest that fits the usable area of displayId. `density` is pixels per window
// unit (above 1 on a scaled Wayland or macOS display).
SDL_Point getWindowSize(const DisplaySettings &display, Widescreen widescreen, SDL_DisplayID displayId, float density) {
    const SDL_Point shown = getShownSize(display.overscanCrop, getScreenWidth(widescreen));
    s32 scale = static_cast<s32>(display.scale);
    if (display.scale == autoScale) {
        SDL_Rect usable{};
        if (SDL_GetDisplayUsableBounds(displayId, &usable)) {
            const s32 width = static_cast<s32>(static_cast<float>(usable.w) * density);
            const s32 height = static_cast<s32>(static_cast<float>(usable.h) * density);
            scale = std::max(1, std::min(width / shown.x, height / shown.y));
        } else {
            logWarning("%s: SDL_GetDisplayUsableBounds: %s", __func__, SDL_GetError());
            scale = static_cast<s32>(fixedScale);
        }
    }
    return {static_cast<s32>(std::lround(static_cast<float>(shown.x * scale) / density)),
        static_cast<s32>(std::lround(static_cast<float>(shown.y * scale) / density))};
}

SDL_Gamepad *findGamepad(const std::vector<SDL_Gamepad *> &gamepads, SDL_JoystickID id) {
    for (SDL_Gamepad *pad : gamepads)
        if (SDL_GetGamepadID(pad) == id)
            return pad;
    return nullptr;
}

void logWindowSize(SDL_Window *window) {
    s32 width = 0, height = 0, pixelWidth = 0, pixelHeight = 0;
    SDL_GetWindowSize(window, &width, &height);
    SDL_GetWindowSizeInPixels(window, &pixelWidth, &pixelHeight);
    const bool fullscreen = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN;
    const SDL_DisplayMode *mode = SDL_GetWindowFullscreenMode(window);
    logInfo("window: %dx%d pixels, %dx%d in window units, %s%s", pixelWidth, pixelHeight, width, height,
        fullscreen ? "fullscreen" : "windowed", fullscreen && mode ? " exclusive" : "");
}

void setWindowIcon(SDL_Window *window) {
    SDL_Surface *icon = SDL_LoadPNG_IO(SDL_IOFromConstMem(iconPng, sizeof iconPng), true);
    if (!icon || !SDL_SetWindowIcon(window, icon))
        logInfo("%s: %s", __func__, SDL_GetError());    // some Wayland compositors have no window icons
    SDL_DestroySurface(icon);
}
}

Platform::Platform(Gpu &gpu, Pad &pad, Display &display, const Config &config)
    : gpu(gpu), pad(pad), runtimeDisplay(display), picture(gpu), display(config.display),
      widescreenSetting(config.render.widescreen), widescreen(config.render.widescreen) {
    // Window units are points on a scaled Wayland display; the size is fitted again once its pixel density is known.
    const SDL_DisplayID primary = SDL_GetPrimaryDisplay();
    const SDL_Point size = getWindowSize(this->display, getResolvedWidescreen(widescreen, getDisplayAspect(primary)),
        primary, 1.0f);
    window = SDL_CreateWindow(appName, size.x, size.y, SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (config.hiddenWindows ? SDL_WINDOW_HIDDEN : 0));
    if (!window)
        failSdl("SDL_CreateWindow");
    setWindowIcon(window);
    gpu.claimWindow(window);
    gpu.addUser({[](void *self) { static_cast<Platform *>(self)->releaseDevice(); },
        [](void *self) { static_cast<Platform *>(self)->restoreDevice(); }, this});
    gpu.windowRecreates = true;
    if (!SDL_InitSubSystem(SDL_INIT_GAMEPAD))
        failSdl("SDL_InitSubSystem");
    eventType = SDL_RegisterEvents(1);
    if (!eventType)
        failSdl("SDL_RegisterEvents");
    applySettings(config);
    updateRefreshRate();
}

void Platform::updateRefreshRate() {
    const SDL_DisplayMode *mode = SDL_GetCurrentDisplayMode(SDL_GetDisplayForWindow(window));
    double rate = mode && mode->refresh_rate > 0 ? mode->refresh_rate : 60;
    if (mode && mode->refresh_rate_numerator > 0 && mode->refresh_rate_denominator > 0)
        rate = static_cast<double>(mode->refresh_rate_numerator) / mode->refresh_rate_denominator;
    if (rate != refreshRate)
        logInfo("%s: %.3f Hz", __func__, rate);
    refreshRate = rate;
    if (const SDL_DisplayID displayId = SDL_GetDisplayForWindow(window); displayId && displayId != rangeDisplay) {
        rangeDisplay = displayId;
        vrrRange = readVrrRange(window, displayId);
    }
    updateCapRate();
}

void Platform::updateCapRate() {
    const u32 cap = display.fpsCap;
    const double rate = vsync ? getVsyncCapRate(cap, refreshRate) : cap;
    if (rate != fpsCapRate && vsync && !isEvenCap(cap, refreshRate))
        logInfo("%s: FPS cap %u shows %.2f images a second with V-Sync at %.3f Hz, %u refreshes each", __func__, cap,
            rate, refreshRate, countCapRefreshes(cap, refreshRate));
    fpsCapRate = rate;
}

void Platform::applySettings(const Config &config) {
    const DisplaySettings &next = config.display;
    const bool resize = next.scale != display.scale || next.overscanCrop != display.overscanCrop ||
                        config.render.widescreen != widescreenSetting ||
                        resolveScreenMode(next.screenMode, false) != resolveScreenMode(display.screenMode, false);
    setScreenMode(window, next.screenMode);
    setPresentMode(*this, next.vsync);
    display = next;
    readyScreen = {};
    updateCapRate();
    widescreenSetting = config.render.widescreen;
    widescreen = getResolvedWidescreen(widescreenSetting, getDisplayAspect(SDL_GetDisplayForWindow(window)));
    if (resize)
        fitWindow();
    publishDisplayMetrics();
    // Held buttons are released so a changed binding leaves none pressed.
    pad.setButtons(allButtons, false);
    axisButtons = 0;
    inputMap = makeInputMap(config.input);
}

void Platform::publishDisplayMetrics() {
    s32 width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    runtimeDisplay.windowPixelHeight.store(height);
    runtimeDisplay.widescreen.store(widescreen);
}

void Platform::fitWindow() {
    if (resolveScreenMode(display.screenMode, false) != ScreenMode::windowed)
        return;
    const SDL_Point size =
        getWindowSize(display, widescreen, SDL_GetDisplayForWindow(window), SDL_GetWindowPixelDensity(window));
    // A maximized window keeps its size until restored; some desktops (Plasma Bigscreen) maximize every new window.
    if ((SDL_GetWindowFlags(window) & SDL_WINDOW_MAXIMIZED) && !SDL_RestoreWindow(window))
        logWarning("%s: SDL_RestoreWindow: %s", __func__, SDL_GetError());
    if (!SDL_SetWindowSize(window, size.x, size.y))
        logWarning("%s: SDL_SetWindowSize: %s", __func__, SDL_GetError());
}

Platform::~Platform() {
    gpu.windowRecreates = false;
    gpu.removeUser(this);
    SDL_WaitForGPUIdle(gpu.device);
    for (SDL_Gamepad *pad : gamepads)
        SDL_CloseGamepad(pad);
    SDL_QuitSubSystem(SDL_INIT_GAMEPAD);
    if (keptImage)
        SDL_ReleaseGPUTexture(gpu.device, keptImage);
    if (readyImage)
        SDL_ReleaseGPUTexture(gpu.device, readyImage);
    gpu.releaseWindow(window);
    SDL_DestroyWindow(window);
}

void Platform::releaseDevice() {
    // An acquired swapchain image is given back by a submit, which fails harmlessly on a lost device.
    if (commands)
        SDL_SubmitGPUCommandBuffer(commands);
    commands = nullptr;
    target = nullptr;
    if (keptImage)
        SDL_ReleaseGPUTexture(gpu.device, keptImage);
    keptImage = nullptr;
    keptWidth = keptHeight = 0;
    keptFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
    if (readyImage)
        SDL_ReleaseGPUTexture(gpu.device, readyImage);
    readyImage = nullptr;
    readyWidth = readyHeight = 0;
    readyFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
    readyScreen = {};
    picture.releaseObjects();
}

void Platform::restoreDevice() {
    framesInFlight = 2;  // a new device's
    setPresentMode(*this, display.vsync);
    updateCapRate();
}

// SDL_OpenGamepad and SDL_CloseGamepad run on the window thread; their time is logged to see whether a hotplug stalls
// presents.
void Platform::addGamepad(SDL_JoystickID id) {
    const u64 start = SDL_GetTicksNS();
    SDL_Gamepad *added = SDL_OpenGamepad(id);
    const double ms = static_cast<double>(SDL_GetTicksNS() - start) / SDL_NS_PER_MS;
    if (!added) {
        logWarning("%s: SDL_OpenGamepad: %s", __func__, SDL_GetError());
        return;
    }
    gamepads.push_back(added);
    logInfo("gamepad added: %s (opened in %.1f ms, %zu connected)", SDL_GetGamepadName(added), ms, gamepads.size());
    if (!gamepad)
        gamepad = added;
    if (pad.setConnected(true))
        logInfo("pad connected: gamepad");
}

void Platform::removeGamepad(SDL_JoystickID id) {
    SDL_Gamepad *removed = findGamepad(gamepads, id);
    if (!removed)
        return;
    std::erase(gamepads, removed);
    if (removed == gamepad) {
        releaseAxisButtons();
        gamepad = gamepads.empty() ? nullptr : gamepads.back();
    }
    const std::string name = SDL_GetGamepadName(removed);
    const u64 start = SDL_GetTicksNS();
    SDL_CloseGamepad(removed);
    const double ms = static_cast<double>(SDL_GetTicksNS() - start) / SDL_NS_PER_MS;
    logInfo("gamepad removed: %s (closed in %.1f ms, %zu connected)", name.c_str(), ms, gamepads.size());
    if (gamepads.empty()) {
        logWarning("no gamepad left, the game sees no controller until a key or a gamepad is used");
        pad.setConnected(false);
    }
}

// The stick and trigger buttons of the last used gamepad go up when another one takes over or it is removed.
void Platform::releaseAxisButtons() {
    pad.setButtons(axisButtons, false);
    axisButtons = 0;
    hotkeyAxesHeld = 0;
}

void Platform::useGamepad(SDL_Gamepad *used) {
    if (used == gamepad)
        return;
    releaseAxisButtons();
    gamepad = used;
}

WindowEvents Platform::waitEvents(std::optional<std::chrono::steady_clock::time_point> until) {
    WindowEvents events;
    SDL_Event event;
    if (until) {
        // The event wait counts whole milliseconds: it ends early and a sleep takes the rest, so presents come on time.
        const auto wait = std::chrono::floor<std::chrono::milliseconds>(*until - std::chrono::steady_clock::now());
        if (!SDL_WaitEventTimeout(&event, static_cast<Sint32>(std::max<s64>(wait.count(), 0)))) {
            std::this_thread::sleep_until(*until);
            events.due = true;
            return events;
        }
    } else if (!SDL_WaitEvent(&event))
        failSdl("SDL_WaitEvent");
    do {
        if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
            events.closeRequested = true;
        else if (event.type == SDL_EVENT_AUDIO_DEVICE_REMOVED && !event.adevice.recording) {
            if (onAudioLost)
                onAudioLost();
        } else if ((event.type >= SDL_EVENT_DISPLAY_FIRST && event.type <= SDL_EVENT_DISPLAY_LAST) ||
                   event.type == SDL_EVENT_WINDOW_DISPLAY_CHANGED) {
            logInfo("display changed (event %u)", event.type);
            widescreen = getResolvedWidescreen(widescreenSetting, getDisplayAspect(SDL_GetDisplayForWindow(window)));
            if (display.scale == autoScale)
                fitWindow();
            updateRefreshRate();
            publishDisplayMetrics();
            events.displayChanged = true;
        } else if (event.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED) {
            fitWindow();
            publishDisplayMetrics();
            events.displayChanged = true;
        } else if (event.type == SDL_EVENT_WINDOW_EXPOSED || event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
            if (event.type == SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED) {
                logWindowSize(window);
                publishDisplayMetrics();
                events.displayChanged = true;
            }
            events.redraw = true;
        } else if (event.type == SDL_EVENT_WINDOW_FOCUS_GAINED || event.type == SDL_EVENT_WINDOW_FOCUS_LOST) {
            focused = event.type == SDL_EVENT_WINDOW_FOCUS_GAINED;
            events.focusChanged = true;
        } else if (event.type == SDL_EVENT_KEY_DOWN && event.key.key == SDLK_RETURN && (event.key.mod & SDL_KMOD_ALT)) {
            if (!event.key.repeat)
                events.toggleScreenMode = true;
        } else if (event.type == SDL_EVENT_KEY_DOWN || event.type == SDL_EVENT_KEY_UP) {
            if (event.key.down && !event.key.repeat)
                for (u32 i = 0; i < hotkeyCount; i++)
                    if (inputMap.hotkeyKeys[i] != SDLK_UNKNOWN && event.key.key == inputMap.hotkeyKeys[i])
                        events.stateRequest = getHotkeyRequest(i);
            const u16 buttons = getKeyButtons(inputMap, event.key.key);
            pad.setButtons(buttons, event.key.down);
            if (event.key.down && buttons && pad.setConnected(true))
                logInfo("pad connected: keyboard");
        } else if (event.type == SDL_EVENT_GAMEPAD_ADDED) {
            addGamepad(event.gdevice.which);
        } else if (event.type == SDL_EVENT_GAMEPAD_REMOVED) {
            removeGamepad(event.gdevice.which);
        } else if (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN || event.type == SDL_EVENT_GAMEPAD_BUTTON_UP) {
            SDL_Gamepad *from = findGamepad(gamepads, event.gbutton.which);
            if (!from)
                continue;
            u16 buttons = getGamepadButtons(inputMap, static_cast<SDL_GamepadButton>(event.gbutton.button));
            if (event.gbutton.down) {
                useGamepad(from);
                for (u32 i = 0; i < hotkeyCount; i++) {
                    const GamepadCombo &combo = inputMap.hotkeyCombos[i];
                    if (combo.press.button == event.gbutton.button && isHeld(from, combo.hold))
                        events.stateRequest = getHotkeyRequest(i);
                }
                buttons &= ~getHotkeyMask(inputMap, from);
            }
            pad.setButtons(buttons, event.gbutton.down);
        } else if (event.type == SDL_EVENT_GAMEPAD_AXIS_MOTION) {
            SDL_Gamepad *from = findGamepad(gamepads, event.gaxis.which);
            if (!from || (from != gamepad && !getAxisButtons(inputMap, from)))
                continue;
            useGamepad(from);
            for (u32 i = 0; i < hotkeyCount; i++) {
                const GamepadCombo &combo = inputMap.hotkeyCombos[i];
                if (combo.press.axis == SDL_GAMEPAD_AXIS_INVALID)
                    continue;
                const u32 bit = 1u << i;
                const bool pressed = isHeld(gamepad, combo.press);
                if (pressed && !(hotkeyAxesHeld & bit) && isHeld(gamepad, combo.hold))
                    events.stateRequest = getHotkeyRequest(i);
                hotkeyAxesHeld = pressed ? hotkeyAxesHeld | bit : hotkeyAxesHeld & ~bit;
            }
            const u16 held = getAxisButtons(inputMap, gamepad) & ~(getHotkeyMask(inputMap, gamepad) & ~axisButtons);
            pad.setButtons(axisButtons & ~held, false);
            pad.setButtons(held & ~axisButtons, true);
            axisButtons = held;
        } else if (event.type == eventType && PlatformEvent(event.user.code) == PlatformEvent::vblank)
            events.vblank = true;
        else if (event.type == eventType && PlatformEvent(event.user.code) == PlatformEvent::frame)
            events.frame = true;
        else if (event.type == eventType)
            events.gameEnded = true;
    } while (SDL_PollEvent(&event));
    return events;
}

void Platform::postEvent(PlatformEvent platformEvent) {
    SDL_Event event{};
    event.type = eventType;
    event.user.code = static_cast<s32>(platformEvent);
    if (!SDL_PushEvent(&event))
        failSdl("SDL_PushEvent");
}

void Platform::rumble(const RumbleRequest &request) {
    if (gamepad && !SDL_RumbleGamepad(gamepad, request.low, request.high, request.milliseconds) && !rumbleFailed) {
        logInfo("%s: %s", __func__, SDL_GetError());    // a gamepad without motors, logged once
        rumbleFailed = true;
    }
}

bool Platform::acquire() try {
    if (commands)
        return true;
    commands = SDL_AcquireGPUCommandBuffer(gpu.device);
    if (!commands)
        failGpu("SDL_AcquireGPUCommandBuffer");
    target = nullptr;
    Uint32 width = 0, height = 0;
    if (!SDL_WaitAndAcquireGPUSwapchainTexture(commands, window, &target, &width, &height)) {
        if (!presentFailed)
            logWarning("%s: SDL_WaitAndAcquireGPUSwapchainTexture: %s, skipping presents", __func__, SDL_GetError());
        presentFailed = true;
        SDL_CancelGPUCommandBuffer(commands);
        commands = nullptr;
        return false;
    }
    if (presentFailed)
        logInfo("%s: presenting again", __func__);
    presentFailed = false;
    targetWidth = width;
    targetHeight = height;
    return true;
} catch (const GpuLost &lost) {
    gpu.setLost(lost);
    return false;
}

void Platform::present(const Screen &screen, const std::string &notice, bool keep) try {
    if (!acquire())
        return;
    // The swapchain image is not the renderer's, so the wait for it runs without the lock.
    std::lock_guard hold(gpu.commandMutex);
    const SDL_GPUTextureFormat format = SDL_GetGPUSwapchainTextureFormat(gpu.device, window);
    const u32 width = targetWidth, height = targetHeight;
    const bool ready = readyScreen.texture && readyScreen == screen && readyNotice == notice && readyWidth == width &&
                       readyHeight == height && readyFormat == format;
    readyScreen = {};
    if (target && keep && ready) {
        copyImage(gpu.counts, commands, readyImage, target, width, height);
        std::swap(keptImage, readyImage);
        std::swap(keptWidth, readyWidth);
        std::swap(keptHeight, readyHeight);
        std::swap(keptFormat, readyFormat);
    } else if (target && keep) {
        if (!keptImage || keptWidth != width || keptHeight != height || keptFormat != format) {
            if (keptImage)
                SDL_ReleaseGPUTexture(gpu.device, keptImage);
            keptImage = createTexture(gpu.device, format, width, height);
            keptWidth = width;
            keptHeight = height;
            keptFormat = format;
        }
        picture.draw(commands, screen, {target, format, width, height}, display, notice, keptImage);
    } else if (target)
        picture.draw(commands, screen, {target, format, width, height}, display, notice);
    submitPresent();
} catch (const GpuLost &lost) {
    gpu.setLost(lost);
}

bool Platform::canRepeat() {
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    return keptImage && keptWidth == static_cast<u32>(width) && keptHeight == static_cast<u32>(height) &&
           keptFormat == SDL_GetGPUSwapchainTextureFormat(gpu.device, window);
}

void Platform::repeat() try {
    if (!acquire())
        return;
    std::lock_guard hold(gpu.commandMutex);
    // A swapchain image of another size shows nothing new; the acquired image still has to be submitted.
    if (target && targetWidth == keptWidth && targetHeight == keptHeight)
        copyImage(gpu.counts, commands, keptImage, target, targetWidth, targetHeight);
    submitPresent();
} catch (const GpuLost &lost) {
    gpu.setLost(lost);
}

void Platform::prepare(const Screen &screen, const std::string &notice) try {
    int width = 0, height = 0;
    SDL_GetWindowSizeInPixels(window, &width, &height);
    const SDL_GPUTextureFormat format = SDL_GetGPUSwapchainTextureFormat(gpu.device, window);
    readyScreen = {};
    if (!screen.texture || width <= 0 || height <= 0)
        return;
    std::lock_guard hold(gpu.commandMutex);
    if (!readyImage || readyWidth != static_cast<u32>(width) || readyHeight != static_cast<u32>(height) ||
        readyFormat != format) {
        if (readyImage)
            SDL_ReleaseGPUTexture(gpu.device, readyImage);
        readyImage = createTexture(gpu.device, format, static_cast<u32>(width), static_cast<u32>(height));
        readyWidth = static_cast<u32>(width);
        readyHeight = static_cast<u32>(height);
        readyFormat = format;
    }
    SDL_GPUCommandBuffer *drawing = SDL_AcquireGPUCommandBuffer(gpu.device);
    if (!drawing)
        failGpu("SDL_AcquireGPUCommandBuffer");
    picture.draw(drawing, screen, {readyImage, format, readyWidth, readyHeight}, display, notice);
    if (!SDL_SubmitGPUCommandBuffer(drawing))
        failGpu("SDL_SubmitGPUCommandBuffer");
    readyScreen = screen;
    readyNotice = notice;
} catch (const GpuLost &lost) {
    gpu.setLost(lost);
}

void Platform::submitPresent() {
    const bool submitted = SDL_SubmitGPUCommandBuffer(commands);
    commands = nullptr;
    target = nullptr;
    if (!submitted)
        failGpu("SDL_SubmitGPUCommandBuffer");
}

void Platform::setFramesInFlight(u32 frames) {
    if (frames == framesInFlight)
        return;
    // SDL waits for the GPU here, so no renderer submit may run beside it.
    std::lock_guard hold(gpu.commandMutex);
    if (!SDL_SetGPUAllowedFramesInFlight(gpu.device, frames))
        logWarning("%s: SDL_SetGPUAllowedFramesInFlight: %s", __func__, SDL_GetError());
    else
        framesInFlight = frames;
}
}

