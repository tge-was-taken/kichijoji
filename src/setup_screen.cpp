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
constexpr s32 valueColumns = 56;
constexpr const char *setupTitle = "Setup";
constexpr const char *intro = "Choose your SMT1 (PlayStation 1) disc. For English, also choose the English patch.";
constexpr const char *hints = "Enter/A choose  Del/X clear  Esc quit  Or drop files here";
constexpr std::array<const char *, setupRowCount> setupRowIds{"image", "patch", "start", "quit"};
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

// Shows the tail of `path`, or `unset` greyed out when it is empty.
void setValue(Rml::ElementDocument *document, const char *id, const std::filesystem::path &path, const char *unset) {
    setText(document, id, path.empty() ? unset : getTextTail(path.string(), valueColumns));
    document->GetElementById(id)->SetClass("unset", path.empty());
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
    ui.listen(document, "focus", [this](Rml::Event &event) {
        if (const s32 row = findRow(setupRowIds, event.GetTargetElement()); row >= 0)
            state.row = static_cast<SetupRow>(row);
    }, true);
    ui.listen(document, "click", [this](Rml::Event &event) {
        const s32 row = findRow(setupRowIds, event.GetTargetElement());
        if (row < 0 || state.busy)
            return;
        state.row = static_cast<SetupRow>(row);
        if (state.row == SetupRow::image || state.row == SetupRow::patch)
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
    ui.listen(document, "keydown", [this](Rml::Event &event) {
        const auto key = event.GetParameter<s32>("key_identifier", 0);
        if (key == Rml::Input::KI_ESCAPE)
            ready = false;
        else if (key == Rml::Input::KI_DELETE || key == Rml::Input::KI_BACK) {
            if (state.row == SetupRow::image)
                state.input.image.clear();
            else if (state.row == SetupRow::patch)
                state.input.patch.clear();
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
            if (!browser->choice->empty()) {
                (browserRow == SetupRow::patch ? state.input.patch : state.input.image) = *browser->choice;
                state.message.clear();
            }
            browser.reset();
            document->GetElementById(setupRowIds[static_cast<s32>(browserRow)])->Focus(true);
        }
    } else if (event.type == SDL_EVENT_QUIT)
        ready = false;
    else if (state.busy)
        return;
    else if (event.type == SDL_EVENT_DROP_FILE && event.drop.data)
        addSetupFile(state, event.drop.data);
    else
        ui.handleEvent(event);
}

void SetupScreen::openBrowser(SetupRow row) {
    const std::filesystem::path &current = row == SetupRow::patch ? state.input.patch : state.input.image;
    std::filesystem::path start = current.empty() ? std::filesystem::path(state.input.image).parent_path() : current.parent_path();
    browserRow = row;
    browser = std::make_unique<FileBrowser>(ui, row == SetupRow::patch ? "Choose the English patch" : "Choose the disc",
        start.empty() ? disc.parent_path() : start, row == SetupRow::patch ? patchExtensions : discExtensions);
}

void SetupScreen::update() {
    if (state.busy && setup.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
        state.busy = false;
        state.message = setup.get();
        if (state.message.empty())
            ready = true;
        else
            offerUnknownDisc(state);
    } else if (const s32 percent = progress.percent; state.busy)
        state.message = percent >= 0 ? "Reading the disc... " + std::to_string(percent) + "%" : "Setting up...";
    setValue(document, "image-value", state.input.image, "(choose)");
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
