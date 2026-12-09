#pragma once
#include "config.h"
#include "display.h"
#include "gpu.h"
#include "pad.h"
#include "present.h"
#include "refresh.h"
#include "save_state.h"
#include <array>
#include <functional>
#include <span>
#include <vector>

struct SDL_Window;
struct SDL_Gamepad;

namespace smt {
/// Events the runtime posts to the window loop from other threads.
enum class PlatformEvent : s32 { vblank, gameEnded, frame };

/// What the events handled by Platform::waitEvents asked for.
struct WindowEvents {
    bool closeRequested = false;
    bool vblank = false;
    bool frame = false;  ///< the renderer set a frame
    bool gameEnded = false;
    bool focusChanged = false;
    bool toggleScreenMode = false;  ///< Alt+Enter
    bool redraw = false;  ///< the window was exposed or resized, so it needs a present without a new image
    bool due = false;     ///< the wait reached its time without an event
    StateRequest stateRequest = StateRequest::none;  ///< a save state hotkey was pressed
    bool displayChanged = false;  ///< the display or window size changed, so render auto settings resolve again
};
/// A gamepad button or axis (a trigger) by SDL value; both invalid for none.
struct GamepadInput {
    s32 button = -1;  ///< SDL_GamepadButton
    s32 axis = -1;    ///< SDL_GamepadAxis
};
/// A gamepad hotkey "hold+press": fires when `press` goes down while `hold` is held.
struct GamepadCombo {
    GamepadInput hold, press;
};

/// InputSettings resolved to SDL values: binding row i presses buttons[i].
struct InputMap {
    std::array<u16, boundButtonCount> buttons{};        ///< pad bits, Circle and Cross swapped by the confirm setting
    std::array<u32, boundButtonCount> keys{};           ///< SDL_Keycode, SDLK_UNKNOWN for none
    std::array<s32, boundButtonCount> gamepadButtons{}; ///< SDL_GamepadButton, SDL_GAMEPAD_BUTTON_INVALID for none
    std::array<s32, boundButtonCount> gamepadAxes{};    ///< SDL_GamepadAxis, SDL_GAMEPAD_AXIS_INVALID for none
    bool stickAsDpad = true;
    s16 deadZone = 0;  ///< stick travel before it presses a direction
    std::array<u32, hotkeyCount> hotkeyKeys{};  ///< SDL_Keycode of each Hotkey, SDLK_UNKNOWN for none
    std::array<GamepadCombo, hotkeyCount> hotkeyCombos{};
};

/// The SDL window on the process main thread: keyboard and gamepad input, events and present of the newest screen.
struct Platform {
    /// Opens a window on the gpu device with config's display and input settings; aborts when SDL fails. Keys set `pad`.
    Platform(Gpu &gpu, Pad &pad, Display &display, const Config &config);
    ~Platform();
    Platform(const Platform &) = delete;
    Platform &operator=(const Platform &) = delete;
    /// Applies the display and input settings; the window size changes only when display.scale does.
    void applySettings(const Config &config);
    /// Sizes a window in windowed mode by display.scale on the display it is on.
    void fitWindow();
    /// Waits for an event, or until `until` when given, and handles it and the others pending.
    WindowEvents waitEvents(std::optional<std::chrono::steady_clock::time_point> until = std::nullopt);
    /// Reads the refresh rate of the window's display into refreshRate, and its VRR range when the display changed.
    void updateRefreshRate();
    /// Sets fpsCapRate from display.fps_cap, the present mode and the refresh rate.
    void updateCapRate();
    /// Wakes waitEvents with a PlatformEvent; thread safe.
    void postEvent(PlatformEvent event);
    /// Runs the last used gamepad's motors as the request says (zero speeds stop them); nothing without a gamepad.
    void rumble(const RumbleRequest &request);
    /// Waits for the window's next swapchain image, which the next present() or repeat() draws into. @return false
    /// while the window has none (minimized, or the swapchain is being recreated)
    bool acquire();
    /// Draws the screen into the window by the display settings, black around it, and presents; acquires first when
    /// acquire() was not called, skipped while there is no swapchain image. With `keep` the picture is also kept, so
    /// repeat() can show it again; the picture prepare() drew of this screen is copied instead of drawn.
    void present(const Screen &screen, const std::string &notice, bool keep = false);
    /// Presents the kept image again by a copy; skipped when the swapchain image is not its size.
    void repeat();
    /// Draws the picture of the next slot's screen ahead into the ready image, so present() with keep only copies it
    /// when the screen and notice are still the same.
    void prepare(const Screen &screen, const std::string &notice);
    /// Frames the GPU may work on at once (1 to 3); 1 keeps a busy GPU from queueing presents.
    void setFramesInFlight(u32 frames);
    /// Submits the acquired swapchain image for presenting.
    void submitPresent();
    /// Releases the GPU objects before a lost device is replaced, and sets up the new device (GpuUser).
    void releaseDevice();
    void restoreDevice();
    /// Whether repeat() can show the kept image in the window as it is now.
    bool canRepeat();

    /// ApplyRequestedSettings' render auto resolution: the window's pixel height and its display's aspect, so
    /// render.internal_scale auto and render.widescreen auto resolve to what the window shows.
    void publishDisplayMetrics();
    void addGamepad(u32 id);
    void removeGamepad(u32 id);
    void releaseAxisButtons();
    void useGamepad(SDL_Gamepad *used);
    Gpu &gpu;
    Pad &pad;  ///< port 1 follows the keyboard
    Display &runtimeDisplay;  ///< the runtime's Display: render auto settings' window height and aspect go here
    Present picture;  ///< draws the screen into the window
    std::function<void()> onAudioLost;  ///< called on the window thread when the audio playback device is removed
    SDL_Window *window = nullptr;
    std::vector<SDL_Gamepad *> gamepads;       ///< every connected gamepad; all drive port 1
    SDL_Gamepad *gamepad = nullptr;            ///< the last one used: its stick and triggers count, it rumbles
    u16 axisButtons = 0;                       ///< buttons held by the stick and triggers
    u32 hotkeyAxesHeld = 0;                    ///< bit per Hotkey: its press axis is past the threshold
    u32 eventType = 0;                         ///< the SDL event type of PlatformEvent
    bool focused = true;                       ///< the window has the keyboard focus
    double refreshRate = 60;                   ///< Hz of the display the window is on
    RefreshRange vrrRange;                     ///< of the display the window is on: its EDID's, or the assumed minimum
    u32 rangeDisplay = 0;                      ///< SDL_DisplayID vrrRange was read for
    double fpsCapRate = 0;                     ///< display.fps_cap as shown: with V-Sync a whole number of refreshes apart
    bool vsync = true;                         ///< presents show at a refresh (FIFO, or mailbox with V-Sync on)
    bool mailbox = false;                      ///< V-Sync by mailbox: a newer image replaces a waiting one
    bool rumbleFailed = false;                 ///< a rumble call failed (logged)
    bool presentFailed = false;                ///< the last swapchain acquire failed (logged once)
    u32 framesInFlight = 2;                    ///< SDL's default
    SDL_GPUCommandBuffer *commands = nullptr;  ///< holds the acquired swapchain image until present() or repeat()
    SDL_GPUTexture *target = nullptr;          ///< the acquired swapchain image; null when the window has none
    u32 targetWidth = 0, targetHeight = 0;
    /// The last picture drawn with keep, in the swapchain's format and size; null when none.
    SDL_GPUTexture *keptImage = nullptr;
    u32 keptWidth = 0, keptHeight = 0;
    SDL_GPUTextureFormat keptFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
    /// The picture prepare() drew, of readyScreen and readyNotice; swapped with the kept image when presented.
    SDL_GPUTexture *readyImage = nullptr;
    u32 readyWidth = 0, readyHeight = 0;
    SDL_GPUTextureFormat readyFormat = SDL_GPU_TEXTUREFORMAT_INVALID;
    Screen readyScreen;
    std::string readyNotice;
    DisplaySettings display;                   ///< as last applied
    Widescreen widescreenSetting = Widescreen::off;  ///< render.widescreen as last applied
    Widescreen widescreen = Widescreen::off;   ///< widescreenSetting with auto resolved for the window's display
    InputMap inputMap;
};
}
