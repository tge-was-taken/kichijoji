#pragma once
#include "types.h"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

union SDL_Event;
namespace Rml {
class ElementDocument;
}

namespace smt {
struct Ui;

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
