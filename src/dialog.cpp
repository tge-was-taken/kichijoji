// The port's message dialogs, drawn with RmlUi in place of OS message boxes. Their document is res/ui/dialog.rml.
#include "dialog.h"
#include "config.h"
#include "log.h"
#include "ui.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <string_view>
#include <utility>

namespace smt {
namespace {
constexpr const char *buttonIdPrefix = "button-";
bool dialogsEnabled = false;
std::optional<s32> dialogAnswer;

enum class NoteBlock : u8 { none, title, heading, item, paragraph };
constexpr const char *noteBlockClasses[] = {"", "title", "heading", "item", "paragraph"};

// RML for Markdown notes: # and ## headings, - and * items with their wrapped lines, paragraphs; backticks dropped.
std::string getNotesRml(std::string_view markdown) {
    std::string rml, block;
    NoteBlock kind = NoteBlock::none;
    const auto close = [&] {
        if (kind == NoteBlock::none)
            return;
        std::erase(block, '`');
        rml += std::string("<div class=\"") + noteBlockClasses[static_cast<u32>(kind)] + "\">" +
            (kind == NoteBlock::item ? "<div class=\"bullet\">-</div>" : "") +
            Rml::StringUtilities::EncodeRml(block) + "</div>";
        kind = NoteBlock::none;
        block.clear();
    };
    constexpr std::pair<std::string_view, NoteBlock> markers[] = {
        {"# ", NoteBlock::title}, {"## ", NoteBlock::heading}, {"- ", NoteBlock::item}, {"* ", NoteBlock::item}};
    while (!markdown.empty()) {
        const std::size_t end = markdown.find('\n');
        std::string_view line = markdown.substr(0, end);
        markdown.remove_prefix(end == std::string_view::npos ? markdown.size() : end + 1);
        while (!line.empty() && (line.back() == '\r' || line.back() == ' '))
            line.remove_suffix(1);
        while (!line.empty() && line.front() == ' ')
            line.remove_prefix(1);
        if (line.empty()) {
            close();
            continue;
        }
        NoteBlock start = NoteBlock::paragraph;
        for (const auto &[marker, markerKind] : markers)
            if (line.starts_with(marker)) {
                line.remove_prefix(marker.size());
                start = markerKind;
                break;
            }
        // A line of text goes on an open item or paragraph; a heading is one line.
        if (start == NoteBlock::paragraph && (kind == NoteBlock::item || kind == NoteBlock::paragraph))
            block += ' ';
        else {
            close();
            kind = start;
        }
        block += line;
    }
    close();
    return rml;
}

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
    document->GetElementById("message")->SetInnerRML(Rml::StringUtilities::EncodeRml(this->dialog.text));
    document->GetElementById("notes")->SetInnerRML(getNotesRml(this->dialog.notes));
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
    const auto isPressed = [&](SDL_Keycode key, SDL_GamepadButton button) {
        return (event.type == SDL_EVENT_KEY_DOWN && event.key.key == key) ||
            (event.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN && event.gbutton.button == button);
    };
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        choice = dialog.cancel;
    else if (isPressed(SDLK_PAGEUP, SDL_GAMEPAD_BUTTON_LEFT_SHOULDER))
        scrollText(-1);
    else if (isPressed(SDLK_PAGEDOWN, SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER))
        scrollText(1);
    else
        ui.handleEvent(event);
}

void DialogScreen::scrollText(s32 pages) {
    constexpr float lineHeight = 16.0f;
    Rml::Element *text = document->GetElementById("text");
    text->SetScrollTop(text->GetScrollTop() + static_cast<float>(pages) * (text->GetClientHeight() - lineHeight));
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
