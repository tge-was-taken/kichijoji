#include "config.h"
#include "log.h"
#include "migrate.h"
#include "settings.h"
#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <filesystem>
#include <string_view>

namespace smt {
namespace {
// Parses the decimal after option in arg into value. @return whether arg is that option, nothing if malformed
std::optional<bool> parseNumber(std::string_view arg, std::string_view option, u32 &value) {
    if (!arg.starts_with(option))
        return false;
    const std::string_view text = arg.substr(option.size());
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc() || end != text.data() + text.size())
        return std::nullopt;
    return true;
}

// $variable, else $HOME/fallback: an XDG base directory.
std::filesystem::path getXdgDir(const char *variable, const char *fallback) {
    if (const char *dir = std::getenv(variable); dir && dir[0] == '/')
        return dir;
    const char *home = std::getenv("HOME");
    return std::filesystem::path(home ? home : "") / fallback;
}

// A frame number of --dump-frame or a size of --dump-window: decimal, from 1.
std::optional<u32> parseFrame(std::string_view text) {
    u32 frame = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), frame);
    if (error != std::errc() || end != text.data() + text.size() || frame == 0)
        return std::nullopt;
    return frame;
}

// Exactly bytes.size() bytes as hex digits, two per byte.
bool parseHexBytes(std::string_view text, std::span<u8> bytes) {
    if (text.size() != bytes.size() * 2)
        return false;
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        const auto [end, error] = std::from_chars(text.data() + i * 2, text.data() + i * 2 + 2, bytes[i], 16);
        if (error != std::errc() || end != text.data() + i * 2 + 2)
            return false;
    }
    return true;
}

// Whether arg is --GROUP.KEY=VALUE.
bool isSettingArg(std::string_view arg) {
    const std::size_t equals = arg.find('=');
    return arg.starts_with("--") && equals != std::string_view::npos && arg.substr(0, equals).find('.') != std::string_view::npos;
}

// Applies one GROUP.KEY=VALUE. @return whether the key is known and the value valid
bool applySettingArg(Config &config, std::string_view arg) {
    const std::size_t equals = arg.find('=');
    const std::string_view key = arg.substr(0, equals);
    const Setting *setting = findSetting(key);
    if (!setting) {
        logError("unknown setting %.*s", static_cast<int>(key.size()), key.data());
        return false;
    }
    if (const std::string error = setSetting(config, *setting, arg.substr(equals + 1)); !error.empty()) {
        logError("%s", error.c_str());
        return false;
    }
    return true;
}
}

std::optional<Config> Config::parse(std::span<char *const> args) {
    Config config;
    // Default paths are relative to the executable's directory unless absolute.
    const std::filesystem::path exeDir = args.empty() ? std::filesystem::path() : std::filesystem::path(args[0]).parent_path();
    config.disc = (exeDir / SMT_DISC_DIR).string();
    config.exeDir = exeDir.string();
    // An AppImage runs from a read-only mount: the user's files go to the XDG folders, and setup looks for the disc
    // image beside the .AppImage file.
    for (const char *variable : {"USERNAME", "USER", "LOGNAME"})
        if (config.userName.empty())
            if (const char *name = std::getenv(variable))
                config.userName = name;
    if (const char *appDir = std::getenv("APPDIR"))
        config.appDir = appDir;
    DataFolders folders{exeDir, exeDir, exeDir}, oldFolders = folders;
    if (const char *appImage = std::getenv("APPIMAGE"); appImage && appImage[0]) {
        config.appImage = true;
        config.appImageFile = appImage;
        const std::filesystem::path data = getXdgDir("XDG_DATA_HOME", ".local/share"),
            configHome = getXdgDir("XDG_CONFIG_HOME", ".config"), state = getXdgDir("XDG_STATE_HOME", ".local/state");
        folders = {data / appId, configHome / appId, state / appId};
        oldFolders = {data / "smt1", configHome / "smt1", state / "smt1"};
        config.disc = (folders.data / "data").string();
        config.exeDir = std::filesystem::path(appImage).parent_path().string();
    }
    bool logDirGiven = false;
    bool settingsGiven = false;
    for (const char *argument : args.subspan(args.empty() ? 0 : 1)) {
        const std::string_view arg(argument);
        if (arg == "--hidden-windows") {
            config.hiddenWindows = true;
            continue;
        }
        if (arg == "--headless") {
            config.headless = true;
            continue;
        }
        if (arg == "--uncapped") {
            config.uncapped = true;
            continue;
        }
        if (arg == "--timer-vblanks") {
            config.timerVblanks = true;
            continue;
        }
        if (arg.starts_with("--frame-log=")) {
            config.frameLog = arg.substr(12);
            continue;
        }
        if (arg.starts_with("--stall-log=")) {
            config.stallLog = arg.substr(12);
            continue;
        }
        if (arg.starts_with("--gpu-log=")) {
            config.gpuLog = arg.substr(10);
            continue;
        }
        if (arg == "--dump-window") {
            config.dumpWindow = true;
            continue;
        }
        if (arg.starts_with("--dump-window=")) {
            const std::string_view size = arg.substr(14);
            const std::size_t times = size.find('x');
            const std::optional<u32> width = parseFrame(size.substr(0, times));
            const std::optional<u32> height =
                times == std::string_view::npos ? std::nullopt : parseFrame(size.substr(times + 1));
            if (!width || !height)
                return std::nullopt;
            config.dumpWindow = true;
            config.dumpWindowWidth = *width;
            config.dumpWindowHeight = *height;
            continue;
        }
        if (arg == "--dump-screen") {
            config.dumpScreen = true;
            continue;
        }
        if (arg.starts_with("--disc=")) {
            config.disc = arg.substr(7);
            continue;
        }
        if (arg.starts_with("--card=")) {
            config.card = arg.substr(7);
            continue;
        }
        if (arg.starts_with("--log-dir=")) {
            config.logDir = arg.substr(10);
            logDirGiven = true;
            continue;
        }
#ifdef SMT_CRASH_TEST
        if (arg.starts_with("--crash=")) {
            config.crash = arg.substr(8);
            continue;
        }
        if (u32 answer = 0; arg.starts_with("--dialog-answer=")) {
            if (parseNumber(arg, "--dialog-answer=", answer) != true)
                return std::nullopt;
            config.dialogAnswer = static_cast<s32>(answer);
            continue;
        }
        if (arg.starts_with("--update-source=")) {
            config.updateSource = arg.substr(16);
            continue;
        }
        if (arg.starts_with("--update-key=")) {
            if (!parseHexBytes(arg.substr(13), config.updateKey))
                return std::nullopt;
            continue;
        }
#endif
        if (arg == "--load-autosave") {
            config.loadAutosave = true;
            continue;
        }
        if (arg.starts_with("--crash-screen=")) {
            config.crashScreen = arg.substr(15);
            continue;
        }
        if (arg.starts_with("--script=")) {
            config.script = arg.substr(9);
            continue;
        }
        if (arg.starts_with("--setup=")) {
            config.setupImage = arg.substr(8);
            continue;
        }
        if (arg.starts_with("--patch=")) {
            config.setupPatch = arg.substr(8);
            continue;
        }
        if (arg.starts_with("--dump-data=")) {
            config.dumpData = arg.substr(12);
            continue;
        }
        if (arg.starts_with("--write-settings=")) {
            config.writeSettings = arg.substr(17);
            continue;
        }
        if (arg.starts_with("--preset=")) {
            const std::string_view name = arg.substr(9);
            const auto found = std::ranges::find(presetNames, name);
            if (found == std::end(presetNames)) {
                logError("unknown preset %.*s", static_cast<int>(name.size()), name.data());
                return std::nullopt;
            }
            config.preset = static_cast<Preset>(found - std::begin(presetNames));
            continue;
        }
        if (arg.starts_with("--settings=")) {
            config.settingsFile = arg.substr(11);
            settingsGiven = true;
            continue;
        }
        if (isSettingArg(arg)) {
            config.settingArgs.emplace_back(arg.substr(2));
            continue;
        }
        if (u32 scale = 0; arg.starts_with("--scale=")) {
            if (parseNumber(arg, "--scale=", scale) != true || scale == 0)
                return std::nullopt;
            config.settingArgs.push_back("display.scale=" + std::to_string(scale));
            continue;
        }
        if (arg.starts_with("--dump-frame=")) {
            for (std::string_view text = arg.substr(13);;) {
                const std::size_t comma = text.find(',');
                const std::string_view item = text.substr(0, comma);
                const std::size_t dash = item.find('-');
                const std::optional<u32> first = parseFrame(item.substr(0, dash));
                const std::optional<u32> last = dash == std::string_view::npos ? first : parseFrame(item.substr(dash + 1));
                if (!first || !last || *last < *first)
                    return std::nullopt;
                for (u32 frame = *first; frame <= *last; ++frame)
                    config.dumpFrames.push_back(frame);
                if (comma == std::string_view::npos)
                    break;
                text = text.substr(comma + 1);
            }
            continue;
        }
        if (arg.starts_with("--dump-audio=")) {
            config.dumpAudio = arg.substr(13);
            continue;
        }
        if (arg.starts_with("--dump-primitives=")) {
            config.dumpPrimitives = arg.substr(18);
            continue;
        }
        if (arg.starts_with("--write-dump=")) {
            config.writeDump = arg.substr(13);
            continue;
        }
        if (arg.starts_with("--play-dump=")) {
            config.playDump = arg.substr(12);
            config.headless = true;
            continue;
        }
        if (arg.starts_with("--cut-dump=")) {
            config.cutDump = arg.substr(11);
            continue;
        }
        bool matched = false;
        for (const auto &[option, value] : {std::pair{"--frames=", &config.frames}, {"--dump-movie=", &config.dumpMovie}, {"--hang-seconds=", &config.hangSeconds},
                 {"--write-dump-from=", &config.writeDumpFrom}, {"--play-until=", &config.playUntil},
                 {"--crash-pid=", &config.crashPid}}) {
            const std::optional<bool> parsed = parseNumber(arg, option, *value);
            if (!parsed)
                return std::nullopt;
            matched = matched || *parsed;
        }
        if (!matched)
            return std::nullopt;
    }
    config.migrated = migrateOldData(oldFolders, folders);
    if (!logDirGiven && !config.headless)
        config.logDir = (folders.state / "logs").string();
    if (!settingsGiven && !config.headless)
        config.settingsFile = (folders.config / settingsFileName).string();
    // Tests and comparisons run the original game unless they ask for more.
    if (config.headless)
        applyPreset(config, Preset::original);
    if (!config.settingsFile.empty()) {
        const Config defaults = config;
        config.settingsError = readSettingsFile(config.settingsFile, config);
        if (!config.settingsError.empty()) {
            logError("%s; the file is not used", config.settingsError.c_str());
            config.display = defaults.display;
            config.render = defaults.render;
            config.audio = defaults.audio;
            config.input = defaults.input;
            config.play = defaults.play;
            config.language = defaults.language;
        }
    }
    if (config.preset)
        applyPreset(config, *config.preset);
    for (const std::string &arg : config.settingArgs)
        if (!applySettingArg(config, arg))
            return std::nullopt;
    if (config.uncapped)
        config.display.vsync = false;
    // The self update replaces files beside the exe, which the AppImage mount does not allow.
    if (config.appImage)
        config.online.autoUpdate = false;
    if (config.card.empty() && !config.headless)
        config.card = (folders.data / "saves" / cardFileName).string();
    return config;
}
}
