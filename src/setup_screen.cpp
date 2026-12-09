// The first-run screens, shown in a window of their own before the game's: the setup screen, which makes the disc
// folder from the player's disc image, and the online screen. Their documents are res/ui/setup.rml and online.rml.
#include "setup.h"
#include "dialog.h"
#include "settings.h"
#include "ui.h"
#include "gpu.h"
#include "log.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <array>
#include <memory>

namespace smt {
namespace {
constexpr s32 valueColumns = 46;
constexpr const char *setupTitle = "Setup";
constexpr const char *intro = "Choose your SMT1 (PlayStation 1) disc. For English, also choose the English patch.";
constexpr const char *hints = "Enter/A choose  Del/X clear  Ctrl+V paste  Esc quit  Or drop files";
constexpr std::array<const char *, setupRowCount> setupRowIds{"image", "patch", "start", "quit"};
constexpr std::array<const char *, 2> fileValueIds{"image-value", "patch-value"};
constexpr const char *onlineTitle = "Updates and crash reports";
constexpr const char *onlineIntro = "You can change these later in CONFIG.";
constexpr const char *onlineUpdateText = "Gets new versions and asks to restart.";
constexpr const char *onlineHints = "Enter/A change  Esc quit";
constexpr std::array<const char *, onlineRowCount> onlineRowIds{"auto-update", "crash-reports", "continue"};

void setText(Rml::ElementDocument *document, const char *id, std::string_view text) {
    Rml::Element *element = document->GetElementById(id);
    const Rml::String rml = Rml::StringUtilities::EncodeRml(Rml::String(text));
    if (element && element->GetInnerRML() != rml)
        element->SetInnerRML(rml);
}

// Shows the tail of `path` in its text field, or `unset` greyed out when it is empty.
void setValue(Rml::ElementDocument *document, const char *id, const std::filesystem::path &path, const char *unset) {
    auto *input = static_cast<Rml::ElementFormControlInput *>(document->GetElementById(id));
    const Rml::String text = path.empty() ? unset : getTextTail(getUtf8Text(path), valueColumns);
    if (input->GetValue() != text)
        input->SetValue(text);
    input->SetClass("unset", path.empty());
}

bool isFileRow(SetupRow row) { return row == SetupRow::image || row == SetupRow::patch; }

// The image or patch row whose text field is `element`.
std::optional<SetupRow> findFileValue(Rml::Element *element) {
    for (size_t i = 0; element && i < fileValueIds.size(); ++i)
        if (element->GetId() == fileValueIds[i])
            return static_cast<SetupRow>(i);
    return std::nullopt;
}

// The row whose element is `element` or holds it, or -1.
s32 findRow(std::span<const char *const> ids, Rml::Element *element) {
    for (; element; element = element->GetParentNode())
        for (size_t i = 0; i < ids.size(); ++i)
            if (element->GetId() == ids[i])
                return static_cast<s32>(i);
    return -1;
}

}

SetupScreen::SetupScreen(Ui &ui, const SetupInput &input, const std::string &problem, const std::filesystem::path &disc)
    : ui(ui), document(ui.loadDocument("setup.rml")), disc(disc), state{input, SetupRow::start, problem, false} {
    offerUnknownDisc(state);
    setText(document, "title", setupTitle);
    setText(document, "intro", intro);
    setText(document, "image-label", "Disc");
    setText(document, "patch-label", "English patch");
    setText(document, "start", "Start");
    setText(document, "quit", "Quit");
    setText(document, "hints", hints);
    setText(document, "image-browse", "Browse");
    setText(document, "patch-browse", "Browse");
    ui.listen(document, "focus", [this](Rml::Event &event) {
        if (const s32 row = findRow(setupRowIds, event.GetTargetElement()); row >= 0)
            state.row = static_cast<SetupRow>(row);
        if (const std::optional<SetupRow> row = findFileValue(event.GetTargetElement()); row && !state.busy) {
            editingRow = row;
            const std::filesystem::path &file = *row == SetupRow::patch ? state.input.patch : state.input.image;
            auto *input = static_cast<Rml::ElementFormControlInput *>(event.GetTargetElement());
            const std::string text = getUtf8Text(file);
            input->SetValue(text);
            selectText = true;
        }
    }, true);
    ui.listen(document, "blur", [this](Rml::Event &event) {
        if (editingRow && findFileValue(event.GetTargetElement()) == editingRow)
            finishEditing(true);
    }, true);
    ui.listen(document, "click", [this](Rml::Event &event) {
        const s32 row = findRow(setupRowIds, event.GetTargetElement());
        if (row < 0 || state.busy || findFileValue(event.GetTargetElement()))
            return;
        state.row = static_cast<SetupRow>(row);
        if (isFileRow(state.row) && event.GetTargetElement()->GetId().ends_with("-browse"))
            openFileDialog(state.row);
        else if (isFileRow(state.row))
            openBrowser(state.row);
        else if (state.row == SetupRow::quit)
            ready = false;
        else if (state.input.image.empty())
            state.message = "Choose the disc first.";
        else if (std::string problem = checkInstallSpace(this->disc); !problem.empty()) {
            state.message = problem;
            dialog = std::make_unique<DialogScreen>(this->ui, Dialog{setupTitle, std::move(problem), {"OK"}, 0, {}});
        } else {
            state.busy = true;
            state.message = "Setting up...";
            SetupInput input = state.input;
            input.allowUnknownDisc = input.patch.empty() && input.image == state.unknownDisc;
            setup = std::async(std::launch::async, runSetup, input, this->disc, &progress);
        }
    });
    // The text fields take their keys before the bubble phase.
    ui.listen(document, "keydown", [this](Rml::Event &event) {
        const auto key = event.GetParameter<s32>("key_identifier", 0);
        if (editingRow && findFileValue(event.GetTargetElement()) &&
            (key == Rml::Input::KI_RETURN || key == Rml::Input::KI_NUMPADENTER || key == Rml::Input::KI_ESCAPE)) {
            event.StopPropagation();
            finishEditing(key != Rml::Input::KI_ESCAPE);
        }
    }, true);
    ui.listen(document, "keydown", [this](Rml::Event &event) {
        const auto key = event.GetParameter<s32>("key_identifier", 0);
        if (findFileValue(event.GetTargetElement()))
            return;
        if (key == Rml::Input::KI_ESCAPE)
            ready = false;
        else if (key == Rml::Input::KI_DELETE || key == Rml::Input::KI_BACK) {
            if (isFileRow(state.row) && !state.busy)
                setFile(state.row, {});
        } else if (key == Rml::Input::KI_V && event.GetParameter<s32>("ctrl_key", 0) && isFileRow(state.row) && !state.busy) {
            Rml::String text;
            Rml::GetSystemInterface()->GetClipboardText(text);
            if (const std::filesystem::path file = getTypedPath(text); !file.empty())
                setFile(state.row, file);
        }
    });
    document->GetElementById(setupRowIds[static_cast<s32>(state.row)])->Focus(true);
    update();
    logInfo("%s: shown", __func__);
}

void SetupScreen::handleEvent(const SDL_Event &event) {
    if (dialog && event.type != SDL_EVENT_QUIT) {
        dialog->handleEvent(event);
        if (dialog->choice)
            dialog.reset();
    } else if (browser && event.type != SDL_EVENT_QUIT) {
        browser->handleEvent(event);
        if (browser->choice) {
            if (!browser->choice->empty())
                setFile(browserRow, *browser->choice);
            browser.reset();
            document->GetElementById(setupRowIds[static_cast<s32>(browserRow)])->Focus(true);
        }
    } else if (event.type == SDL_EVENT_QUIT)
        ready = false;
    else if (state.busy)
        return;
    else if (event.type == SDL_EVENT_DROP_FILE && event.drop.data) {
        if (editingRow)
            document->GetElementById(setupRowIds[static_cast<s32>(*editingRow)])->Focus(true);
        addSetupFile(state, getPathFromUtf8(event.drop.data));
    } else
        ui.handleEvent(event);
}

void SetupScreen::setFile(SetupRow row, const std::filesystem::path &file) {
    (row == SetupRow::patch ? state.input.patch : state.input.image) = file;
    state.message.clear();
}

void SetupScreen::finishEditing(bool keep) {
    const SetupRow row = *editingRow;
    editingRow.reset();
    auto *input = static_cast<Rml::ElementFormControlInput *>(document->GetElementById(fileValueIds[static_cast<s32>(row)]));
    const std::filesystem::path &current = row == SetupRow::patch ? state.input.patch : state.input.image;
    if (const std::filesystem::path typed = getTypedPath(input->GetValue()); keep && typed != current)
        setFile(row, typed);
    input->SetValue("");
    Rml::Element *rowElement = document->GetElementById(setupRowIds[static_cast<s32>(row)]);
    if (document->GetFocusLeafNode() == input)
        rowElement->Focus(true);
    update();
}

std::filesystem::path SetupScreen::getStartFolder(SetupRow row) const {
    const std::filesystem::path &current = row == SetupRow::patch ? state.input.patch : state.input.image;
    const std::filesystem::path start = current.empty() ? state.input.image.parent_path() : current.parent_path();
    return start.empty() ? disc.parent_path() : start;
}

void SetupScreen::openFileDialog(SetupRow row) {
    if (fileDialog)
        return;
    browserRow = row;
    fileDialog = std::make_shared<FileDialogResult>();
    showFileDialog(ui.window, getStartFolder(row), row == SetupRow::patch ? "English patch" : "Disc images",
        row == SetupRow::patch ? patchExtensions : discExtensions, fileDialog);
}

void SetupScreen::openBrowser(SetupRow row) {
    browserRow = row;
    browser = std::make_unique<FileBrowser>(ui, row == SetupRow::patch ? "Choose the English patch" : "Choose the disc",
        getStartFolder(row), row == SetupRow::patch ? patchExtensions : discExtensions);
}

void SetupScreen::update() {
    if (fileDialog) {
        std::unique_lock lock(fileDialog->mutex);
        if (fileDialog->file) {
            const std::filesystem::path file = *fileDialog->file;
            const bool failed = fileDialog->failed;
            lock.unlock();
            fileDialog.reset();
            if (!file.empty())
                setFile(browserRow, file);
            if (ui.window)
                SDL_RaiseWindow(ui.window);
            document->GetElementById(setupRowIds[static_cast<s32>(browserRow)])->Focus(true);
            if (failed)
                openBrowser(browserRow);
        }
    }
    if (state.busy && setup.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        state.busy = false;
        state.message = setup.get();
        if (state.message.empty())
            ready = true;
        else
            offerUnknownDisc(state);
    } else if (const s32 percent = progress.percent; state.busy)
        state.message = percent >= 0 ? "Reading the disc... " + std::to_string(percent) + "%" : "Setting up...";
    if (editingRow && selectText) {
        // After the document update, which resets the selection of a changed value.
        auto *input = static_cast<Rml::ElementFormControlInput *>(document->GetElementById(fileValueIds[static_cast<s32>(*editingRow)]));
        document->UpdateDocument();
        input->SetSelectionRange(0, static_cast<s32>(input->GetValue().size()));
    }
    selectText = false;
    if (editingRow != SetupRow::image)
        setValue(document, "image-value", state.input.image, "(choose)");
    if (editingRow != SetupRow::patch)
        setValue(document, "patch-value", state.input.patch, "(none)");
    setText(document, "message", state.message);
    document->SetClass("busy", state.busy);
}

bool runSetupScreen(const Config &config, const std::string &problem) {
    SetupInput input{config.setupImage, config.setupPatch};
    if (input.image.empty())
        input = loadSetupInput(config.disc);
    if (std::error_code error; input.image.empty() || !std::filesystem::exists(input.image, error))
        if (SetupInput found = findBundledSetupInput(config); !found.image.empty())
            input = found;
    std::optional<bool> ready;
    runUiScreen<SetupScreen>(SMT_APP_NAME " setup", [&](const SetupScreen &screen) {
        ready = screen.ready;
        return screen.ready.has_value();
    }, input, problem, std::filesystem::path(config.disc));
    logInfo("%s: %s", __func__, *ready ? "disc ready" : "quit");
    return *ready;
}

OnlineScreen::OnlineScreen(Ui &ui, const OnlineSettings &initial)
    : ui(ui), document(ui.loadDocument("online.rml")), state{initial, OnlineRow::start} {
    setText(document, "title", onlineTitle);
    setText(document, "intro", onlineIntro);
    setText(document, "auto-update-label", "Automatic updates");
    setText(document, "auto-update-about", onlineUpdateText);
    setText(document, "crash-reports-label", "Crash reports");
    setText(document, "crash-reports-about", crashReportContents);
    setText(document, "continue", "Continue");
    setText(document, "hints", onlineHints);
    ui.listen(document, "focus", [this](Rml::Event &event) {
        if (const s32 row = findRow(onlineRowIds, event.GetTargetElement()); row >= 0)
            state.row = static_cast<OnlineRow>(row);
    }, true);
    ui.listen(document, "click", [this](Rml::Event &event) {
        const s32 row = findRow(onlineRowIds, event.GetTargetElement());
        if (row < 0)
            return;
        state.row = static_cast<OnlineRow>(row);
        if (activateOnlineRow(state))
            done = true;
    });
    ui.listen(document, "keydown", [this](Rml::Event &event) {
        const auto key = event.GetParameter<s32>("key_identifier", 0);
        if (key == Rml::Input::KI_ESCAPE)
            done = false;
        else if ((key == Rml::Input::KI_LEFT || key == Rml::Input::KI_RIGHT) && state.row != OnlineRow::start)
            activateOnlineRow(state);
    });
    document->GetElementById(onlineRowIds[static_cast<s32>(state.row)])->Focus(true);
    update();
    logInfo("%s: shown", __func__);
}

void OnlineScreen::handleEvent(const SDL_Event &event) {
    if (event.type == SDL_EVENT_QUIT)
        done = false;
    else
        ui.handleEvent(event);
}

void OnlineScreen::update() {
    setText(document, "auto-update-value", state.choices.autoUpdate ? "ON" : "OFF");
    setText(document, "crash-reports-value", state.choices.crashReports ? "ON" : "OFF");
}

std::optional<OnlineSettings> runOnlineScreen(const OnlineSettings &initial) {
    std::optional<bool> done;
    OnlineSettings choices;
    runUiScreen<OnlineScreen>(appName, [&](const OnlineScreen &screen) {
        done = screen.done;
        choices = screen.state.choices;
        return screen.done.has_value();
    }, initial);
    logInfo("%s: %s, automatic updates %s, crash reports %s", __func__, *done ? "continue" : "quit",
        choices.autoUpdate ? "on" : "off", choices.crashReports ? "on" : "off");
    if (!*done)
        return std::nullopt;
    return choices;
}
}
