#pragma once
#include "types.h"
#include <functional>
#include <optional>
#include <string>
#include <vector>

union SDL_Event;
namespace Rml {
class ElementDocument;
}

namespace smt {
struct Ui;

/// A message with a row per button, the port's replacement for an OS message box.
struct Dialog {
    std::string title;
    std::string text;
    std::vector<std::string> buttons;  ///< the first has the focus
    s32 cancel = 0;                    ///< the answer to Esc or closing the window
    /// Called with the pressed button; false keeps the dialog open (Copy, Open folder). None: every button closes it.
    std::function<bool(s32)> onButton;
    std::string notes = {};  ///< Markdown below the text, scrolled with it: # and ## headings, - items and paragraphs
};

/// res/ui/dialog.rml on `ui`, over any document already there; closes its document when destroyed.
class DialogScreen {
public:
    DialogScreen(Ui &ui, Dialog dialog);
    ~DialogScreen();
    DialogScreen(const DialogScreen &) = delete;
    DialogScreen &operator=(const DialogScreen &) = delete;
    void handleEvent(const SDL_Event &event);
    void update() {}
    void press(s32 button);
    /// Scrolls the text and notes by `pages` of their box, less a line (PageUp, PageDown, the shoulder buttons).
    void scrollText(s32 pages);

    Dialog dialog;
    std::optional<s32> choice;  ///< set once a button closed it
    s32 focused = 0;

private:
    Ui &ui;
    Rml::ElementDocument *document;
};

/// Lets runDialog show dialogs: only a player run (a window, no driver script) has someone to answer them.
void enableDialogs(bool enabled);
/// Tests: runDialog presses `button` once the dialog is drawn.
void setDialogAnswer(std::optional<s32> button);
/// Shows `dialog` in a window of its own and waits for a button that closes it; without dialogs enabled only logs it.
/// @return that button, or the cancel button
s32 runDialog(Dialog dialog);
/// runDialog with `text` and an OK button, for an error before or outside the game's window.
void showErrorDialog(const std::string &title, const std::string &text);
}
