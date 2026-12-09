#include "setup.h"
#include "config.h"
#include "cd.h"
#include "log.h"
#include "requirements.h"
#include "settings.h"
#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <limits>
#include <ranges>
#include <string_view>

namespace smt {
namespace {
// The paths setup last used, one per line: image, then patch.
constexpr const char *setupInputName = "setup.txt";

std::string getLowerExtension(const std::filesystem::path &path) {
    std::string extension = path.extension().string();
    std::ranges::transform(extension, extension.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return extension;
}

// A primary volume descriptor at sector 16 of raw 2352-byte or 2048-byte sectors, or a compressed disc image.
bool isDiscImage(const std::filesystem::path &path) {
    const std::string extension = getLowerExtension(path);
    if (extension == ".chd" || extension == ".ecm" || extension == ".zip" || extension == ".7z")
        return getSetupFileKind(path) == SetupFileKind::disc;
    std::ifstream file(extension == ".cue" ? getImageOfCue(path) : path, std::ios::binary);
    for (const std::streamoff at : {16 * 2352 + 24, 16 * 2048}) {
        char magic[6] = {};
        file.clear();
        file.seekg(at);
        if (file.read(magic, sizeof magic) && magic[0] == 1 && std::string_view(magic + 1, 5) == "CD001")
            return true;
    }
    return false;
}
}

std::string checkInstallSpace(const std::filesystem::path &disc) {
    // Files of an earlier setup are overwritten, so their space counts as free.
    constexpr u64 maxBytes = std::numeric_limits<u64>::max();
    u64 available = getFreeSpace(disc);
    for (const InstalledFile &file : getInstalledFiles()) {
        std::error_code error;
        const u64 bytes = std::filesystem::file_size(disc / file.name, error);
        if (!error)
            available = available > maxBytes - bytes ? maxBytes : available + bytes;
    }
    return checkFreeSpace(disc, available, getInstallBytes());
}

std::string runSetup(const SetupInput &input, const std::filesystem::path &disc, ReadProgress *progress) {
    logInfo("setup: %s%s%s into %s", input.image.string().c_str(), input.patch.empty() ? "" : " with ",
        input.patch.string().c_str(), disc.string().c_str());
    if (std::string problem = checkInstallSpace(disc); !problem.empty())
        return problem;
    saveSetupInput(disc, input);
    DiscVersion version = DiscVersion::unknown;
    std::string problem = extractDisc(input, disc, version, progress);
    if (problem.empty())
        problem = Cd(disc).check();
    if (problem.empty())
        logInfo("setup: %s disc ready", version == DiscVersion::english ? "English" : "Japanese");
    return problem;
}

void saveSetupInput(const std::filesystem::path &disc, const SetupInput &input) {
    std::error_code error;
    std::filesystem::create_directories(disc, error);
    std::ofstream file(disc / setupInputName, std::ios::binary | std::ios::trunc);
    for (const std::filesystem::path &path : {input.image, input.patch}) {
        const std::u8string text = path.empty() ? std::u8string() : std::filesystem::absolute(path, error).u8string();
        file.write(reinterpret_cast<const char *>(text.data()), static_cast<std::streamsize>(text.size())) << '\n';
    }
    if (!file)
        logWarning("%s: can't write %s", __func__, (disc / setupInputName).string().c_str());
}

SetupInput loadSetupInput(const std::filesystem::path &disc) {
    std::ifstream file(disc / setupInputName, std::ios::binary);
    std::string image, patch;
    std::getline(file, image);
    std::getline(file, patch);
    const auto toPath = [](const std::string &text) { return std::filesystem::path(std::u8string(text.begin(), text.end())); };
    return {toPath(image), toPath(patch)};
}

SetupInput findSetupInput(const std::filesystem::path &folder) {
    SetupInput input;
    std::error_code error;
    std::vector<std::filesystem::path> files;
    for (const auto &entry : std::filesystem::directory_iterator(folder.empty() ? "." : folder, error))
        if (entry.is_regular_file(error))
            files.push_back(entry.path());
    std::ranges::sort(files);
    for (const char *extension : {".cue", ".bin", ".iso", ".chd", ".ecm", ".zip", ".7z"})
        for (const auto &file : files)
            if (input.image.empty() && getLowerExtension(file) == extension && isDiscImage(file))
                input.image = file;
    for (const char *extension : {".xdelta", ".zip", ".7z"})
        for (const auto &file : files)
            if (input.patch.empty() && file != input.image && getLowerExtension(file) == extension
                && getSetupFileKind(file) == SetupFileKind::patch)
                input.patch = file;
    return input;
}

SetupInput findBundledSetupInput(const Config &config) {
    SetupInput found = findSetupInput(config.exeDir);
    if (found.image.empty() && !config.appDir.empty())
        found = findSetupInput(std::filesystem::path(config.appDir) / "usr" / "share" / (std::string(appId) + "-content"));
    return found;
}

std::string prepareDisc(const Config &config) {
    if (!config.setupImage.empty())
        return runSetup({config.setupImage, config.setupPatch}, config.disc);
    const std::string problem = Cd(config.disc).check();
    if (problem.empty())
        return {};
    std::error_code error;
    const bool started = !std::filesystem::is_empty(config.disc, error) && !error;
    if (started)
        logWarning("%s: %s", __func__, problem.c_str());
    if (const SetupInput found = findBundledSetupInput(config); !found.image.empty())
        return runSetup(found, config.disc);
    if (started)
        return "The game files are incomplete. Choose your disc again.";
    return "The game files are not set up. Put your disc (.cue and .bin, or .chd) next to the game, and the English "
           "patch (.xdelta) for English, then start again.";
}

bool activateOnlineRow(OnlineScreenState &state) {
    if (state.row == OnlineRow::autoUpdate)
        state.choices.autoUpdate = !state.choices.autoUpdate;
    else if (state.row == OnlineRow::crashReports)
        state.choices.crashReports = !state.choices.crashReports;
    return state.row == OnlineRow::start;
}

std::string saveOnlineChoices(const std::string &path, const OnlineSettings &choices) {
    Config file;
    if (std::string problem = readSettingsFile(path, file); !problem.empty())
        return problem;
    file.online = choices;
    return writeSettingsFile(path, file);
}

void addSetupFile(SetupScreenState &state, const std::filesystem::path &file) {
    const SetupFileKind kind = getSetupFileKind(file);
    state.message.clear();
    if (kind == SetupFileKind::none)
        state.message = "This archive has no disc image or English patch.";
    else
        (kind == SetupFileKind::patch ? state.input.patch : state.input.image) = file;
}

void offerUnknownDisc(SetupScreenState &state) {
    if (state.message != unknownDiscText || !state.input.patch.empty())
        return;
    state.unknownDisc = state.input.image;
    state.message += " Choose Start again to use it anyway.";
}

std::filesystem::path getTypedPath(std::string_view text) {
    const auto isSpace = [](char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; };
    while (!text.empty() && isSpace(text.front()))
        text.remove_prefix(1);
    while (!text.empty() && isSpace(text.back()))
        text.remove_suffix(1);
    if (text.size() >= 2 && (text.front() == '"' || text.front() == '\'') && text.back() == text.front())
        text = text.substr(1, text.size() - 2);
    return getPathFromUtf8(text);
}

std::string getTextTail(std::string_view text, size_t columns) {
    if (text.size() <= columns)
        return std::string(text);
    return "..." + std::string(text.substr(text.size() - (columns - 3)));
}
}
