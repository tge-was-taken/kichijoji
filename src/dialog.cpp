// The port's message dialogs, drawn with RmlUi in place of OS message boxes. Their document is res/ui/dialog.rml.
#include "dialog.h"
#include "config.h"
#include "log.h"
#include "ui.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>

namespace smt {
namespace {
constexpr const char *buttonIdPrefix = "button-";
bool dialogsEnabled = false;
std::optional<s32> dialogAnswer;

// The button whose element is `element` or holds it, or -1.
s32 findButton(Rml::Element *element) {
    for (; element; element = element->GetParentNode())
        if (element->GetId().starts_with(buttonIdPrefix))
            return std::stoi(element->GetId().substr(std::char_traits<char>::length(buttonIdPrefix)));
    return -1;
}
}

DialogScreen::DialogScreen(Ui &ui, Dialog dialog) : dialog(std::move(dialog)), ui(ui), document(ui.loadDocument("dialog.rml")) {
    document->GetElementById("title")->SetInnerRML(Rml::StringUtilities::EncodeRml(this->dialog.title));
    document->GetElementById("text")->SetInnerRML(Rml::StringUtilities::EncodeRml(this->dialog.text));
    Rml::Element *rows = document->GetElementById("buttons");
    for (std::size_t i = 0; i < this->dialog.buttons.size(); ++i) {
        Rml::ElementPtr row = document->CreateElement("div");
        row->SetId(buttonIdPrefix + std::to_string(i));
        row->SetClass("row", true);
        row->SetInnerRML(Rml::StringUtilities::EncodeRml(this->dialog.buttons[i]));
        rows->AppendChild(std::move(row));
    }
    ui.listen(document, "focus", [this](Rml::Event &event) {
        if (const s32 button = findButton(event.GetTargetElement()); button >= 0)
            focused = button;
    }, true);
    ui.listen(document, "click", [this](Rml::Event &event) {
        if (const s32 button = findButton(event.GetTargetElement()); button >= 0)
            press(button);
    });
    ui.listen(document, "keydown", [this](Rml::Event &event) {
        if (event.GetParameter<s32>("key_identifier", 0) == Rml::Input::KI_ESCAPE)
            choice = this->dialog.cancel;
    });
    document->Show(Rml::ModalFlag::Modal);
    if (!this->dialog.buttons.empty())
        document->GetElementById(std::string(buttonIdPrefix) + "0")->Focus(true);
    logInfo("%s: %s", __func__, this->dialog.title.c_str());
}

DialogScreen::~DialogScreen() { document->Close(); }

void DialogScreen::press(s32 button) {
    focused = button;
    if (!dialog.onButton || dialog.onButton(button))
        choice = button;
}

void DialogScreen::handleEvent(const SDL_Event &event) {
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        choice = dialog.cancel;
    else
        ui.handleEvent(event);
}

void enableDialogs(bool enabled) { dialogsEnabled = enabled; }

void setDialogAnswer(std::optional<s32> button) { dialogAnswer = button; }

s32 runDialog(Dialog dialog) {
    if (!dialogsEnabled) {
        logInfo("%s: %s not shown, no player", __func__, dialog.title.c_str());
        return dialog.cancel;
    }
    const std::string title = dialog.title;
    s32 choice = dialog.cancel;
    bool drawn = false;
    runUiScreen<DialogScreen>(title.c_str(), [&](DialogScreen &screen) {
        if (dialogAnswer && drawn && !screen.choice)
            screen.press(*dialogAnswer);
        drawn = true;
        choice = screen.choice.value_or(choice);
        return screen.choice.has_value();
    }, std::move(dialog));
    logInfo("%s: %s answered %d", __func__, title.c_str(), choice);
    return choice;
}

void showErrorDialog(const std::string &title, const std::string &text) { runDialog({title, text, {"OK"}, 0, {}}); }
}
