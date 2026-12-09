#pragma once
#include "config.h"
#include "dialog.h"
#include "file_browser.h"
#include "disc_image.h"
#include <filesystem>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

union SDL_Event;
namespace Rml {
class ElementDocument;
}

namespace smt {
struct Ui;

/// A disc image in `folder` (a cue first, then a bin, iso, chd, ecm, zip or 7z) and an English patch (an xdelta, or a
/// zip or 7z holding one) beside it; empty paths when none.
SetupInput findSetupInput(const std::filesystem::path &folder);
/// The disc image and patch beside the executable, else in the AppImage's content folder.
SetupInput findBundledSetupInput(const Config &config);
/// Makes the disc folder ready: extracts it from --setup when given, keeps it when it passes its check, else extracts
/// it from findBundledSetupInput. A missing file or an interrupted setup fails the check.
/// @return what is wrong for the player, empty when the disc folder is ready
std::string prepareDisc(const Config &config);
/// @return what is wrong for the player when the drive holding `disc` has too little space for the game files
std::string checkInstallSpace(const std::filesystem::path &disc);
/// Records `input` in `disc` for the setup screen, then extracts the disc files from it into `disc` and checks them.
/// @return what is wrong for the player, empty when the disc folder is ready
std::string runSetup(const SetupInput &input, const std::filesystem::path &disc, ReadProgress *progress = nullptr);
/// Writes and reads the input setup last used for `disc`; empty paths when there is none.
void saveSetupInput(const std::filesystem::path &disc, const SetupInput &input);
SetupInput loadSetupInput(const std::filesystem::path &disc);

/// A row of the setup screen.
enum class SetupRow : u8 { image, patch, start, quit };
constexpr s32 setupRowCount = 4;

struct SetupScreenState {
    SetupInput input;
    SetupRow row = SetupRow::start;
    std::string message;  ///< the last problem, or what the screen is doing
    bool busy = false;    ///< setup is running
    std::filesystem::path unknownDisc{};  ///< a disc that matched no known copy; Start again uses it anyway
};

/// Takes a chosen or dropped file: an .xdelta, or an archive holding one and no disc, as the patch, anything else as
/// the disc image.
void addSetupFile(SetupScreenState &state, const std::filesystem::path &file);
/// When `state.message` says the disc matched no known copy (and there is no patch), lets a second Start use it.
void offerUnknownDisc(SetupScreenState &state);
/// @return the path typed or pasted as `text`, without the spaces and quotes around it
std::filesystem::path getTypedPath(std::string_view text);
/// @return `text`, or "..." and its last characters when it is longer than `columns`
std::string getTextTail(std::string_view text, size_t columns);


/// The setup screen's document (res/ui/setup.rml) in `ui`: its rows choose the files and run the setup on a thread.
struct SetupScreen {
    /// Shows the document with `input`, `problem` as the message, and `disc` as the folder to set up.
    SetupScreen(Ui &ui, const SetupInput &input, const std::string &problem, const std::filesystem::path &disc);
    /// Passes input to an open dialog or file browser; handles dropped files and quit; passes the rest to the document
    /// unless setup runs.
    void handleEvent(const SDL_Event &event);
    /// Takes the setup's result when it is done and shows the state in the document.
    void update();

    Ui &ui;
    Rml::ElementDocument *document;
    std::filesystem::path disc;
    SetupScreenState state;
    std::future<std::string> setup;
    ReadProgress progress;
    std::optional<bool> ready;  ///< true: the disc folder is ready, false: the player quit
    std::unique_ptr<DialogScreen> dialog;  ///< an error over the document, which takes the input while open
    std::unique_ptr<FileBrowser> browser;  ///< the file browser of browserRow over the document, which takes the input
    SetupRow browserRow = SetupRow::image;
    std::shared_ptr<FileDialogResult> fileDialog;  ///< the OS file dialog of browserRow while it is open
    std::optional<SetupRow> editingRow;            ///< the row whose path is being typed in its text field
    bool selectText = false;                       ///< the next update selects the text field's path, to type over
    /// Opens the file browser for the image or patch row, in the folder of its file.
    void openBrowser(SetupRow row);
    /// Opens the OS file dialog for the image or patch row; the file browser when there is none.
    void openFileDialog(SetupRow row);
    /// Sets the image or patch row's file, and clears the message.
    void setFile(SetupRow row, const std::filesystem::path &file);

private:
    std::filesystem::path getStartFolder(SetupRow row) const;
    void finishEditing(bool keep);
};
/// Shows the setup screen until the disc folder is ready (true) or the player quits (false).
bool runSetupScreen(const Config &config, const std::string &problem);

/// A row of the first-run online screen, which asks for automatic updates and crash reports.
enum class OnlineRow : u8 { autoUpdate, crashReports, start };
constexpr s32 onlineRowCount = 3;

struct OnlineScreenState {
    OnlineSettings choices;
    OnlineRow row = OnlineRow::start;
};

/// Turns the selected choice on or off. @return true when the selected row is start
bool activateOnlineRow(OnlineScreenState &state);
/// Writes `choices` into the settings file at `path`, created with the defaults when missing, keeping its other values.
/// @return an error, empty on success
std::string saveOnlineChoices(const std::string &path, const OnlineSettings &choices);

/// The online screen's document (res/ui/online.rml) in `ui`.
struct OnlineScreen {
    OnlineScreen(Ui &ui, const OnlineSettings &initial);
    /// Handles quit; passes the rest to the document.
    void handleEvent(const SDL_Event &event);
    /// Shows the choices in the document.
    void update();

    Ui &ui;
    Rml::ElementDocument *document;
    OnlineScreenState state;
    std::optional<bool> done;  ///< true: continue, false: the player quit
};
/// Shows the online screen. @return the choices, or nothing when the player quits
std::optional<OnlineSettings> runOnlineScreen(const OnlineSettings &initial);
}
