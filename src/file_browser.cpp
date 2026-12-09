// The port's file browser for gamepads, drawn with RmlUi, and the OS file dialog. Its document is res/ui/files.rml.
#include "file_browser.h"
#include "log.h"
#include "setup.h"
#include "ui.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#ifdef _WIN32
#include <windows.h>
#endif

namespace smt {
void showFileDialog(SDL_Window *window, const std::filesystem::path &folder, const char *filterName,
    const char *extensions, const std::shared_ptr<FileDialogResult> &result) {
    struct Request {
        std::shared_ptr<FileDialogResult> result;
        std::array<SDL_DialogFileFilter, 2> filters;
    };
    auto *request = new Request{result, {{{filterName, extensions}, {"All files", "*"}}}};
    result->folder = folder.empty() ? std::string() : getUtf8Text(folder);
    SDL_ShowOpenFileDialog([](void *data, const char *const *files, int) {
        const std::unique_ptr<Request> request(static_cast<Request *>(data));
        if (!files)
            logWarning("%s: %s", __func__, SDL_GetError());
        std::scoped_lock lock(request->result->mutex);
        request->result->failed = !files;
        request->result->file = files && *files ? getPathFromUtf8(*files) : std::filesystem::path();
    }, request, window, request->filters.data(), static_cast<s32>(request->filters.size()),
        result->folder.empty() ? nullptr : result->folder.c_str(), false);
}

std::vector<std::filesystem::path> getBrowserRoots() {
    std::vector<std::filesystem::path> roots;
#ifdef _WIN32
    const DWORD drives = GetLogicalDrives();
    for (char letter = 'A'; letter <= 'Z'; ++letter)
        if (drives & (1u << (letter - 'A')))
            roots.push_back(std::string(1, letter) + ":\\");
#else
    roots.push_back("/");
    if (const char *home = SDL_GetUserFolder(SDL_FOLDER_HOME); home && *home) {
        std::filesystem::path path(home);
        if (path.filename().empty())
            path = path.parent_path();
        if (path != "/" && !path.empty())
            roots.push_back(path);
    }
#endif
    return roots;
}

namespace {
constexpr const char *entryIdPrefix = "entry-";
constexpr std::size_t folderColumns = 72;

s32 findEntry(Rml::Element *element) {
    for (; element; element = element->GetParentNode())
        if (element->GetId().starts_with(entryIdPrefix))
            return std::stoi(element->GetId().substr(std::char_traits<char>::length(entryIdPrefix)));
    return -1;
}

std::string toLower(std::string text) {
    std::ranges::transform(text, text.begin(), [](char c) { return static_cast<char>(std::tolower(static_cast<u8>(c))); });
    return text;
}
}

FileBrowser::FileBrowser(Ui &ui, const std::string &title, std::filesystem::path start, const char *patterns)
    : folder(std::move(start)), ui(ui), document(ui.loadDocument("files.rml")) {
    for (std::string_view rest = patterns; !rest.empty();) {
        const std::size_t end = std::min(rest.find(';'), rest.size());
        extensions.push_back("." + std::string(rest.substr(0, end)));
        rest.remove_prefix(std::min(end + 1, rest.size()));
    }
    document->GetElementById("title")->SetInnerRML(Rml::StringUtilities::EncodeRml(title));
    ui.listen(document, "focus", [this](Rml::Event &event) {
        if (const s32 entry = findEntry(event.GetTargetElement()); entry >= 0) {
            focused = entry;
            event.GetTargetElement()->ScrollIntoView(false);
        }
    }, true);
    ui.listen(document, "click", [this](Rml::Event &event) {
        if (const s32 entry = findEntry(event.GetTargetElement()); entry >= 0)
            open(static_cast<std::size_t>(entry));
    });
    ui.listen(document, "keydown", [this](Rml::Event &event) {
        const auto key = event.GetParameter<s32>("key_identifier", 0);
        if (key == Rml::Input::KI_ESCAPE)
            choice = std::filesystem::path();
        else if (key == Rml::Input::KI_BACK || key == Rml::Input::KI_DELETE)
            goUp();
    });
    document->Show(Rml::ModalFlag::Modal);
    std::error_code error;
    if (!folder.empty() && !std::filesystem::is_directory(folder, error))
        folder = std::filesystem::current_path(error);
    list();
}

FileBrowser::~FileBrowser() { document->Close(); }

void FileBrowser::list() {
    entries.clear();
    if (folder.empty())
        entries = getBrowserRoots();
    else {
        entries.push_back(folder / "..");
        std::vector<std::filesystem::path> folders, files;
        std::error_code error;
        for (std::filesystem::directory_iterator it(folder, std::filesystem::directory_options::skip_permission_denied, error), end;
             !error && it != end; it.increment(error)) {
            std::error_code typeError;
            if (it->is_directory(typeError))
                folders.push_back(it->path());
            else if (std::ranges::find(extensions, toLower(getUtf8Text(it->path().extension()))) != extensions.end())
                files.push_back(it->path());
        }
        if (error)
            logWarning("%s: %s: %s", __func__, getUtf8Text(folder).c_str(), error.message().c_str());
        const auto byName = [](const auto &a, const auto &b) { return toLower(getUtf8Text(a.filename())) < toLower(getUtf8Text(b.filename())); };
        std::ranges::sort(folders, byName);
        std::ranges::sort(files, byName);
        entries.insert(entries.end(), folders.begin(), folders.end());
        entries.insert(entries.end(), files.begin(), files.end());
    }
    const std::string shown = folder.empty() ? "(drives)" : getTextTail(getUtf8Text(folder), folderColumns);
    document->GetElementById("folder")->SetInnerRML(Rml::StringUtilities::EncodeRml(shown));
    Rml::Element *rows = document->GetElementById("entries");
    while (rows->GetNumChildren() > 0)
        rows->RemoveChild(rows->GetFirstChild());
    for (std::size_t i = 0; i < entries.size(); ++i) {
        std::error_code error;
        const bool isFolder = folder.empty() || i == 0 || std::filesystem::is_directory(entries[i], error);
        const std::string name = folder.empty() ? getUtf8Text(entries[i]) : i == 0 ? ".." : getUtf8Text(entries[i].filename());
        Rml::ElementPtr row = document->CreateElement("div");
        row->SetId(entryIdPrefix + std::to_string(i));
        row->SetClass("row", true);
        row->SetClass("folder", isFolder);
        row->SetInnerRML(Rml::StringUtilities::EncodeRml(isFolder && !folder.empty() && i > 0 ? name + "/" : name));
        rows->AppendChild(std::move(row));
    }
    focused = 0;
    // Laid out now, so the arrow keys find the rows before the next draw.
    document->UpdateDocument();
    if (!entries.empty())
        document->GetElementById(std::string(entryIdPrefix) + "0")->Focus(true);
}

void FileBrowser::goUp() {
    folder = folder.empty() || folder.parent_path() == folder ? std::filesystem::path() : folder.parent_path();
    list();
}

void FileBrowser::open(std::size_t index) {
    if (index >= entries.size())
        return;
    std::error_code error;
    if (!folder.empty() && index == 0)
        goUp();
    else if (folder.empty() || std::filesystem::is_directory(entries[index], error)) {
        folder = entries[index];
        list();
    } else
        choice = entries[index];
}

void FileBrowser::handleEvent(const SDL_Event &event) {
    if (event.type == SDL_EVENT_QUIT || event.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED)
        choice = std::filesystem::path();
    else
        ui.handleEvent(event);
}
}
