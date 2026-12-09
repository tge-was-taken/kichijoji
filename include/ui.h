#pragma once
#include "gpu.h"
#include "types.h"
#include <RmlUi/Core/ObserverPtr.h>
#include <SDL3/SDL_events.h>
#include <functional>
#include <memory>
#include <vector>

struct SDL_Window;
struct SDL_Gamepad;
union SDL_Event;
namespace Rml {
class Context;
class Element;
class ElementDocument;
class Event;
class EventListener;
}

namespace smt {
/// The size the documents are laid out and drawn at, in pixels; the window shows it scaled by a whole number.
constexpr s32 uiWidth = 640;
constexpr s32 uiHeight = 400;
/// How long runUiScreen waits for an event before it updates and draws again.
constexpr s32 uiPollMilliseconds = 50;

struct UiInterfaces;
using UiListener = std::function<void(Rml::Event &)>;

/// RmlUi on the GPU device for the port's own screens: documents from res/ui with the Terminus font, drawn at
/// uiWidth x uiHeight and presented to a window with nearest scaling. One at a time, since RmlUi is global.
struct Ui {
    /// Starts RmlUi; `window` (claimed for gpu's device) may be null to draw offscreen only.
    Ui(Gpu &gpu, SDL_Window *window);
    ~Ui();
    Ui(const Ui &) = delete;
    Ui &operator=(const Ui &) = delete;

    /// Loads and shows res/ui/`name`; aborts when it does not load.
    Rml::ElementDocument *loadDocument(const char *name);
    /// Calls `function` for each `type` event at `element`, or in the capture phase below it when `capture`.
    void listen(Rml::Element *element, const char *type, UiListener function, bool capture = false);
    /// Passes keyboard, text, mouse and gamepad input to the documents: arrows, Tab, Shift+Tab and the d-pad move the
    /// focus, Enter, Space and A press the focused element, Delete, Backspace and X send Delete, a click or the wheel
    /// goes to the element under the pointer. Keeps an element focused, and opens gamepads as they are added.
    void handleEvent(const SDL_Event &event);
    /// Repeats a held d-pad direction, updates and draws the documents, and presents them when there is a window.
    void draw();
    /// @return the last drawn picture, uiWidth x uiHeight RGBA8
    std::vector<u32> readPixels();
    /// Releases the GPU objects before a lost device is replaced, and makes them on the new one (GpuUser).
    void releaseDevice();
    void restoreDevice();

    Gpu &gpu;
    SDL_Window *window;
    Rml::Context *context = nullptr;

private:
    void sendKey(s32 key);
    /// A click on no focusable element focuses the document, where no key reaches an element: focus the last one again.
    void keepFocus();
    /// Tab and Shift+Tab: the next or previous element with tab-index auto in document order, wrapping. RmlUi's own
    /// Shift+Tab finds a row before the elements inside it.
    void moveTabFocus(bool back);
    /// Draws the documents' frame and presents it.
    void present();
    std::unique_ptr<UiInterfaces> interfaces;
    std::vector<std::unique_ptr<Rml::EventListener>> listeners;  ///< freed after Rml::Shutdown closes the documents
    std::vector<SDL_Gamepad *> gamepads;
    Rml::ObserverPtr<Rml::Element> lastFocus;
    s32 heldButton = -1;  ///< SDL_GamepadButton of the held d-pad direction, -1 for none
    u64 nextRepeat = 0;   ///< SDL_GetTicks time of its next repeat
};

/// Makes every openUiWindow window hidden, so it neither shows nor takes the focus (tests).
void setHiddenUiWindows(bool hidden);
/// Opens a window for the port's own screens, 2x the UI size when the display has room, claimed for gpu's device.
SDL_Window *openUiWindow(Gpu &gpu, const char *title);
/// Releases and destroys a window from openUiWindow.
void closeUiWindow(Gpu &gpu, SDL_Window *window);

/// Runs `screen` (handleEvent, update) in a window of its own until `isDone(screen)`.
template <typename Screen, typename... Args> void runUiScreen(const char *title, auto isDone, Args &&...args) {
    Gpu gpu(GpuMode::window);
    SDL_Window *window = openUiWindow(gpu, title);
    {
        Ui ui(gpu, window);
        Screen screen(ui, std::forward<Args>(args)...);
        while (!isDone(screen)) {
            SDL_Event event;
            for (bool wait = true; wait ? SDL_WaitEventTimeout(&event, uiPollMilliseconds) : SDL_PollEvent(&event);
                wait = false)
                screen.handleEvent(event);
            screen.update();
            ui.draw();
        }
    }
    closeUiWindow(gpu, window);
}
}
