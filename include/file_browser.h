#pragma once
#include "types.h"
#include <filesystem>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

union SDL_Event;
struct SDL_Window;
namespace Rml {
class ElementDocument;
}

namespace smt {
struct Ui;

/// A path from UTF-8 text (SDL's and RmlUi's), and the UTF-8 text of a path.
inline std::filesystem::path getPathFromUtf8(std::string_view text) {
    return std::filesystem::path(std::u8string_view(reinterpret_cast<const char8_t *>(text.data()), text.size()));
}
inline std::string getUtf8Text(const std::filesystem::path &path) {
    const std::u8string text = path.u8string();
    return std::string(text.begin(), text.end());
}

/// What the OS file dialog chose, set by its callback on any thread.
struct FileDialogResult {
    std::mutex mutex;
    std::optional<std::filesystem::path> file;  ///< set when closed, empty when cancelled
    bool failed = false;                        ///< there is no OS file dialog
    std::string folder;                         ///< where it opens, kept while it is open
};
/// Opens the OS file dialog over `window` in `folder` for the files with one of the `extensions` ("cue;bin").
void showFileDialog(SDL_Window *window, const std::filesystem::path &folder, const char *filterName,
    const char *extensions, const std::shared_ptr<FileDialogResult> &result);

/// The top level: the drives that exist on Windows, / and the home folder elsewhere.
std::vector<std::filesystem::path> getBrowserRoots();

/// res/ui/files.rml on `ui`, over any document already there: a folder's subfolders and the files with one of the
/// `extensions` ("cue;bin"). Enter opens a folder or chooses a file, Backspace goes up, Esc cancels. Above a root
/// it lists getBrowserRoots().
class FileBrowser {
public:
    FileBrowser(Ui &ui, const std::string &title, std::filesystem::path folder, const char *extensions);
    ~FileBrowser();
    FileBrowser(const FileBrowser &) = delete;
    FileBrowser &operator=(const FileBrowser &) = delete;
    void handleEvent(const SDL_Event &event);
    /// Opens the folder or chooses the file of entry `index`.
    void open(std::size_t index);
    /// Lists the parent folder, or the roots above a root.
    void goUp();

    std::filesystem::path folder;  ///< empty: the roots
    std::vector<std::filesystem::path> entries;
    std::optional<std::filesystem::path> choice;  ///< set when done, empty when cancelled
    s32 focused = 0;

private:
    void list();
    Ui &ui;
    Rml::ElementDocument *document;
    std::vector<std::string> extensions;
};
}
