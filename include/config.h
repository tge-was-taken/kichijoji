#pragma once
#include "types.h"
#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace smt {
/// The window title, dialog title and settings file header name (SMT_APP_NAME in CMakeLists.txt).
inline constexpr const char *appName = SMT_APP_NAME;
/// The program, folder and app id name (SMT_APP_ID in CMakeLists.txt).
inline constexpr const char *appId = SMT_APP_ID;
inline constexpr const char *settingsFileName = "settings.toml";
inline constexpr const char *cardFileName = "memory-card.mcd";

/// Pad buttons in the order of the settings' bindings.
inline constexpr u32 boundButtonCount = 14;

enum class ScreenMode : u8 { automatic, windowed, borderless, fullscreen };
/// automatic is borderless with a window and windowed headless, so headless runs stay the same on every machine.
inline constexpr ScreenMode resolveScreenMode(ScreenMode mode, bool headless) {
    if (mode != ScreenMode::automatic)
        return mode;
    return headless ? ScreenMode::windowed : ScreenMode::borderless;
}
enum class Aspect : u8 { original, stretch };
enum class ConfirmButton : u8 { circle, cross };
enum class Dithering : u8 { original, off };
enum class GeometryPrecision : u8 { original, subpixel };
enum class TextureFiltering : u8 { nearest, bilinear };
/// The picture's width: the PS1's 4:3, or 3D and the 2D map drawn wider with the rest centred. automatic matches the
/// display's aspect: 4:3 or taller is off.
enum class Widescreen : u8 { off, wide16x9, wide21x9, automatic };
enum class OverscanCrop : u8 { none, safeArea };
enum class ScreenFilter : u8 { nearest, sharpBilinear, crt };
enum class CrtMask : u8 { grille, slot };
enum class CrtCurvature : u8 { flat, subtle, normal, strong };
/// Values in the order of include/play.h's BATTLE_SPEED_ constants, which the game code tests.
enum class BattleSpeed : u8 { standard, fast, max, skip };
/// Values in the order of include/play.h's TEXT_SPEED_ constants.
enum class TextSpeed : u8 { normal, fast, instant };
/// Values in the order of include/play.h's MOVEMENT_SPEED_ constants.
enum class MovementSpeed : u8 { standard, fast };
/// Values in the order of include/play.h's RETRY_BATTLE_ constants.
enum class RetryBattle : u8 { off, on };
/// Values in the order of include/play.h's DIFFICULTY_ constants.
enum class Difficulty : u8 { easy, normal, expert, custom };
/// Values in the order of include/rumble.h's RUMBLE_ constants.
enum class Rumble : u8 { off, on };
/// The game text's language; the disc decides when it has only one (docs/settings.md).
enum class TextLanguage : u8 { automatic, japanese, english };
/// Settings groups a player picks at once: vanilla+ (the default) or the original game (docs/settings.md, Presets).
enum class Preset : u8 { vanillaPlus, original };
/// The save state hotkeys, in the order of InputSettings' hotkey bindings.
enum class Hotkey : u8 { saveState, loadState };
inline constexpr u32 hotkeyCount = 2;

/// Settings of the window and its present (docs/settings.md, group display).
struct DisplaySettings {
    ScreenMode screenMode = ScreenMode::automatic;
    u32 scale = 0;              ///< window size in screen pixels per PS1 pixel; 0: the largest that fits the display
    bool vsync = true;          ///< present at the monitor's refresh instead of at once
    u32 fpsCap = 0;             ///< images shown per second at most; 0: up to the display's refresh rate
    Aspect aspect = Aspect::original;
    bool integerScale = false;  ///< scale the picture by whole factors only
    u32 brightness = 100;       ///< percent, 100 shows the screen as drawn
    OverscanCrop overscanCrop = OverscanCrop::none;
    ScreenFilter screenFilter = ScreenFilter::nearest;
    CrtMask crtMask = CrtMask::grille;
    CrtCurvature crtCurvature = CrtCurvature::flat;
    u32 crtIntensity = 100;     ///< percent of the CRT filter's effect over the plain picture
};

/// display.fps_cap's range and the values the options screen steps through.
inline constexpr u32 minFpsCap = 30, maxFpsCap = 360;
inline constexpr u32 fpsCapStops[] = {30, 36, 40, 45, 48, 50, 60, 72, 75, 90, 100, 120, 144, 165, 180, 240, 360};

inline constexpr u32 maxInternalScale = 8;
/// render.internal_scale 0: the smallest whole multiple whose height covers the window, up to maxInternalScale.
inline constexpr u32 autoInternalScale = 0;
/// display.scale 0 resolves to the largest scale that fits; without a display (headless dumps) to fixedScale.
inline constexpr u32 autoScale = 0;
inline constexpr u32 fixedScale = 3;

/// render.internal_scale in effect: `setting` itself, or with autoInternalScale the smallest multiple of 240 lines
/// that covers a `windowPixelHeight` tall window (1 without a height).
inline constexpr u32 getResolvedInternalScale(u32 setting, s32 windowPixelHeight) {
    if (setting != autoInternalScale)
        return setting;
    if (windowPixelHeight <= 0)
        return 1;
    const u32 scale = static_cast<u32>((windowPixelHeight + 239) / 240);
    return std::clamp(scale, 1u, maxInternalScale);
}

/// render.widescreen in effect: `setting` itself, or with automatic the display's aspect: 4:3 or taller is off, up to
/// 2:1 is 16:9, wider is 21:9.
inline constexpr Widescreen getResolvedWidescreen(Widescreen setting, double displayAspect) {
    if (setting != Widescreen::automatic)
        return setting;
    if (displayAspect <= 4.0 / 3.0)
        return Widescreen::off;
    return displayAspect <= 2.0 ? Widescreen::wide16x9 : Widescreen::wide21x9;
}

/// Settings of the renderer (docs/settings.md, group render).
struct RenderSettings {
    u32 internalScale = 1;  ///< VRAM drawn at this multiple of 1024x512
    Dithering dithering = Dithering::original;
    GeometryPrecision geometryPrecision = GeometryPrecision::original;
    TextureFiltering textureFiltering = TextureFiltering::nearest;
    bool frameInterpolation = false;  ///< draw images between the game's frames up to the display's refresh rate
    Widescreen widescreen = Widescreen::off;
    u32 wideFov = 85;  ///< percent of the 3D field of view with widescreen on; less zooms in
    bool operator==(const RenderSettings &) const = default;
};

struct AudioSettings {
    u32 masterVolume = 100;   ///< percent
    u32 movieVolume = 100;    ///< percent of the CD audio (movies)
    bool muteUnfocused = false;
    std::string outputDevice = {};  ///< playback device name; empty: the system's default
};

/// Pad buttons of the bindings: up, down, left, right, cross, circle, triangle, square, L1, R1, L2, R2, start, select.
struct InputSettings {
    std::array<std::string, boundButtonCount> keys = {"Up", "Down", "Left", "Right", "X", "Z", "S", "A", "Q", "W", "E",
        "R", "Return", "Right Shift"};  ///< SDL key names
    std::array<std::string, boundButtonCount> gamepadButtons = {"dpup", "dpdown", "dpleft", "dpright", "a", "b", "y", "x",
        "leftshoulder", "rightshoulder", "lefttrigger", "righttrigger", "start", "back"};  ///< SDL gamepad button or axis names (a is south)
    ConfirmButton confirm = ConfirmButton::circle;
    bool stickAsDpad = true;
    u32 deadZone = 50;  ///< percent of the stick's travel before it presses a direction
    Rumble rumble = Rumble::on;
    u32 rumbleStrength = 100;  ///< percent of each event's motor values
    std::array<std::string, hotkeyCount> hotkeyKeys = {"F5", "F8"};  ///< SDL key names of the Hotkey values
    /// SDL gamepad button or axis names of the Hotkey values; "a+b" fires when b is pressed while a is held.
    std::array<std::string, hotkeyCount> hotkeyGamepad = {"back+lefttrigger", "back+righttrigger"};
};

struct PlaySettings {
    BattleSpeed battleSpeed = BattleSpeed::standard;
    TextSpeed textSpeed = TextSpeed::normal;
    MovementSpeed movementSpeed = MovementSpeed::standard;
    RetryBattle retryBattle = RetryBattle::off;
    bool saveStates = true;  ///< save and load hotkeys, one slot beside the memory card
    bool defaultNames = true; ///< the name entries start with the Steven Report names
    bool autosave = true;    ///< the suspend record on each room or map change, beside the memory card
    Difficulty difficulty = Difficulty::normal;
    u32 damageTaken = 100;    ///< percent of the PS1's damage to the party, with difficulty custom
    u32 damageDealt = 100;    ///< percent of the PS1's damage to the enemies, with difficulty custom
    u32 expGain = 100;        ///< percent of the PS1's battle EXP, with difficulty custom
    u32 moneyGain = 100;      ///< percent of the PS1's battle macca, with difficulty custom
    u32 encounterRate = 100;  ///< percent of the PS1's encounters per step, with difficulty custom
    bool expert = false;      ///< the game's expert mode, with difficulty custom
    bool fixBreakingBugs = true;   ///< fix the src/bugs.tsv rows of category breaking
    bool fixBehaviourBugs = true;  ///< fix the src/bugs.tsv rows of category behaviour
};

struct LanguageSettings {
    TextLanguage text = TextLanguage::automatic;
    bool subtitles = true;  ///< the English patch's movie subtitles
};

/// What the game sends over the network; the first-run screen asks, release builds only act on it.
struct OnlineSettings {
    bool autoUpdate = true;     ///< check for a new release at start, download it and offer a restart
    bool crashReports = true;  ///< send a crash's minidump, report and log
};

/// Settings of the program itself (docs/settings.md, group debug).
struct DebugSettings {
    bool console = false;  ///< Windows: show a console window with the log; read at start
};

/// Options of the native game, parsed once: defaults, then the settings file, then the command line.

struct Config {
    bool headless = false;  ///< --headless: no window, vblanks as fast as the game waits
    bool uncapped = false;  ///< --uncapped: tests and benchmarks: a window, but vblanks as fast as the game waits, no audio device and no V-Sync
    bool hiddenWindows = false;  ///< --hidden-windows: tests: every window is created hidden, so none shows or takes the focus
    bool timerVblanks = false;  ///< --timer-vblanks: threading tests: vblanks on the host clock, beside the game thread
    std::string frameLog;   ///< --frame-log=FILE: write each window present's end time (ns), vblank count, slot time, its frame's due time, position, time it got the swapchain image, slot step, shown frame serial and interpolation delay (ms); none when empty
    std::string stallLog;   ///< --stall-log=FILE: write each GameLoop frame's wall time and the game thread's waits by StallKind (us); none when empty
    std::string gpuLog;     ///< --gpu-log=FILE: write the GPU commands of each renderer submit (S) and window present (P), see writeGpuLog; none when empty
    u32 frames = 0;         ///< --frames=N: end after N game frames; 0 runs until the window closes
    std::string disc;       ///< --disc=DIR: the extracted disc files (manifest.tsv), the build's by default (relative: beside the executable)
    std::string exeDir;     ///< the executable's folder (the .AppImage file's in an AppImage), where setup looks for a disc image
    std::string userName;   ///< the login name from $USERNAME, $USER or $LOGNAME, for scrubbing crash reports
    std::string appDir;     ///< $APPDIR: the AppImage mount, where the bundled disc image is
    bool appImage = false;  ///< run from an AppImage ($APPIMAGE): data, saves, logs and settings in the XDG folders, no self update
    std::string appImageFile;  ///< $APPIMAGE: the .AppImage file, which a new process starts from (the mount ends with this one)
    std::string setupImage; ///< --setup=FILE: extract the disc files from this image (cue, bin or iso) into `disc` first
    std::string setupPatch; ///< --patch=FILE: with --setup, the English patch (xdelta) to apply to the Japanese image
    std::string card;       ///< --card=FILE: memory card 1 image; saves/memory-card.mcd beside the executable when windowed (created on the first save), none when headless
    /// --crash=KIND: make a fault at frame 5 (segv, abort, fpe, trap, terminate, badread, hang), for tests;
    /// hang-window stops the window loop
    std::string crash;
    u32 hangSeconds = 10;   ///< --hang-seconds=N: seconds without a vblank, game vblank wait or window loop pass before a hang report, 0 for none
    std::string logDir;     ///< --log-dir=DIR: log and crash report folder; logs beside the executable when windowed, none when headless
    std::vector<u32> dumpFrames;  ///< --dump-frame=N[,N...]: write VRAM to vram-N.bin after frame N's DrawSync (A-B: a range)
    bool dumpScreen = false;  ///< --dump-screen: with --dump-frame, also write the frame shown to screen-N.png at the internal scale
    bool dumpWindow = false;  ///< --dump-window[=WxH]: with --dump-frame, also write the frame as the window shows it to window-N.png
    u32 dumpWindowWidth = 0, dumpWindowHeight = 0;  ///< --dump-window=WxH: that window's size; 0: by display.scale
    std::string dumpPrimitives;  ///< --dump-primitives=FILE: debug: write each frame's OT packets and view for tools/primitive_match.cs
    std::string writeDump;  ///< --write-dump=FILE: write the GPU traffic as a GPU dump (Redux's format); none when empty
    u32 writeDumpFrom = 0;  ///< --write-dump-from=N: start the GPU dump after frame N's DrawSync; 0: at boot
    std::string playDump;   ///< --play-dump=FILE: play a GPU dump into the renderer instead of the game; --dump-frame counts vsyncs
    u32 playUntil = 0;      ///< --play-until=N: stop the GPU dump after GP0 command N and write vram-command-N.bin
    std::string cutDump;    ///< --cut-dump=FILE: with --play-until, write the dump through command N and a vsync
    u32 dumpMovie = 0;      ///< --dump-movie=N: write VRAM to movie-C.bin at every Nth presented movie frame C; 0: none
    std::string dumpAudio;  ///< --dump-audio=FILE: write every mixed sample to a WAV file; none when empty
    bool loadAutosave = false;  ///< --load-autosave: the title loads the autosave (AUTO) at once, as the crash screen's Restart does
    std::string crashScreen;    ///< --crash-screen=FILE: show crash report FILE in a window, offering a restart, and exit
    u32 crashPid = 0;           ///< --crash-pid=N: the crashed process, which the crash screen's restart waits for
    std::optional<s32> dialogAnswer;  ///< --dialog-answer=N: tests: each dialog is answered with button N once drawn
    std::string updateSource;  ///< --update-source=DIR: tests: check for an update in DIR (getFolderSource), in any build
    std::array<u8, 32> updateKey{};  ///< --update-key=HEX: tests: the Ed25519 public key of --update-source's release.json
    std::string script;  ///< --script=FILE: driver script run from the first frame; none when empty
    std::optional<Preset> preset;  ///< --preset=NAME: applied over the settings file; headless runs start from original
    std::string settingsFile;  ///< --settings=FILE: settings.toml beside the executable when windowed, none when headless
    std::string dumpData;   ///< --dump-data=FILE: after the startup fill write the game data there (writeGameData) and exit
    std::string writeSettings; ///< --write-settings=FILE: write the default settings file there and exit; none when empty
    std::vector<std::string> settingArgs;  ///< GROUP.KEY=VALUE of --GROUP.KEY=VALUE (and --scale), applied over the file
    std::string settingsUnknown;  ///< TOML of settings file keys the table does not know, kept when it is written
    std::string settingsError;    ///< why the settings file was not read (its values are then the defaults)
    std::string migrated;   ///< what migrateOldData moved at startup, for the log; empty when nothing
    DisplaySettings display{.screenFilter = ScreenFilter::sharpBilinear};
    RenderSettings render{.internalScale = autoInternalScale, .dithering = Dithering::off,
        .geometryPrecision = GeometryPrecision::subpixel, .textureFiltering = TextureFiltering::bilinear,
        .frameInterpolation = true, .widescreen = Widescreen::automatic, .wideFov = 100};
    AudioSettings audio;
    InputSettings input;
    PlaySettings play;
    LanguageSettings language;
    OnlineSettings online;
    DebugSettings debug;
    bool onlineAsked = false;  ///< the settings file has online.crash_reports: the first-run screen was answered
    /// @return the config, or nothing when an option or a setting on the command line is unknown or malformed
    static std::optional<Config> parse(std::span<char *const> args);
    static constexpr const char *usage = "usage: kichijoji [--headless] [--uncapped] [--timer-vblanks] [--hidden-windows] [--frame-log=FILE] [--stall-log=FILE] [--gpu-log=FILE] [--frames=N] [--scale=N] [--disc=DIR] [--setup=IMAGE] [--patch=FILE] [--card=FILE] [--dump-frame=N[,N...]] [--dump-screen] [--dump-window[=WxH]] [--dump-movie=N] [--dump-audio=FILE] [--write-dump=FILE] [--write-dump-from=N] [--dump-primitives=FILE] [--play-dump=FILE] [--play-until=N] [--cut-dump=FILE] [--script=FILE] [--load-autosave] [--log-dir=DIR] [--settings=FILE] [--write-settings=FILE] [--dump-data=FILE] [--preset=vanilla+|original] [--GROUP.KEY=VALUE]";
};
}
