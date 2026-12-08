#pragma once
#include "config.h"
#include <span>
#include <string>
#include <string_view>

namespace smt {
enum class SettingType : u8 { flag, number, choice, text, list };
/// How the options screen shows the effect of a value (docs/settings.md, descriptions and previews).
enum class SettingPreview : u8 { none, live, compare, clip };

/// The options screen page a setting's row is on, in the order L1 and R1 step through them.
enum class SettingPage : u8 { gameplay, difficulty, display, render, audio, controls, keyboard, gamepad, online };
inline constexpr u32 settingPageCount = 9;
/// Page names for the heading box: upper case ASCII.
inline constexpr const char *settingPageNames[settingPageCount] = {"GAMEPLAY", "DIFFICULTY", "DISPLAY", "RENDER",
    "AUDIO", "CONTROLS", "KEYBOARD", "GAMEPAD", "ONLINE"};
/// How the options screen shows a number: 100, 100%, X4, or the output height an internal scale suits (1080P).
enum class NumberFormat : u8 { plain, percent, times, resolution };

/// Options screen text per language. ja is UTF-8 limited to the large font's glyphs (include/font.h); en is short
/// enough for the help box in the ASCII font.
struct MenuText {
    const char *en;
    const char *ja;
};

/// The DEFAULTS row that ends every page, its YES NO question and values.
inline constexpr const char *defaultsLabel = "DEFAULTS";
inline constexpr MenuText defaultsHelp = {"Sets every row of this page to its default.",
    "このページのすべてを始めの設定にもどします"};
inline constexpr MenuText defaultsQuestion = {"Set every row of this page to its default?",
    "このページのすべてを始めの設定にもどしますか？"};
inline constexpr const char *defaultsValues[] = {"YES", "NO"};
/// The first port page's ALL DEFAULTS row, which resets every setting of every page.
inline constexpr const char *allDefaultsLabel = "ALL DEFAULTS";
inline constexpr MenuText allDefaultsHelp = {"Sets every setting of every page to its default.",
    "すべてのページのすべてを始めの設定にもどします"};
inline constexpr MenuText allDefaultsQuestion = {"Set every setting of every page to its default?",
    "すべてのページのすべてを始めの設定にもどしますか？"};
/// The PRESET row on the first port page: picks vanilla+ or original for every setting a preset covers.
inline constexpr const char *presetLabel = "PRESET";
inline constexpr const char *presetValues[] = {"VANILLA+", "ORIGINAL"};
inline constexpr MenuText presetHelp = {"Sets many settings at once.",
    "ゲーム、映像、Ｖ－ＳＹＮＣ、振動をまとめて設定します"};
inline constexpr MenuText presetValueHelp[] = {{"Bug fixes, save states, V-Sync, rumble.",
    "バグの修正、セーブステート、Ｖ－ＳＹＮＣ、振動"}, {"The PS1 game as it was.", "ＰＳ１のゲームのまま"}};
/// Marks the original game's value after its help.
inline constexpr MenuText originalMark = {" (original)", "（オリジナル）"};
/// What a crash report sends, for the settings file and the first-run screen.
inline constexpr const char *crashReportContents = "Sends crash details and the log when the game crashes. No saves or "
    "personal data.";
/// The EXIT row's help in English; Japanese shows the game's own text.
inline constexpr const char *exitHelpEnglish = "Closes the options. The CONFIG page is saved.";

/// One row of the settings table, which the settings file, the command line and the options screen read.
struct Setting {
    const char *key;          ///< GROUP.NAME: [GROUP] NAME in the settings file, --GROUP.NAME=VALUE on the command line
    SettingType type;
    const char *label;
    const char *description;  ///< what the setting changes, in plain words
    std::span<const char *const> choices = {};        ///< a choice's value names, in its enum's order
    u32 minimum = 0, maximum = 0;                     ///< a number's range; values outside are clamped
    const char *zeroName = nullptr;  ///< number: 0 is also allowed, written as this name and shown upper case
    std::span<const u32> stops = {};  ///< number: the values left and right step through, else `step` apart
    u32 originalChoices = 0;  ///< flag or choice: bit v set when value v is the original game's
    u32 originalNumber = 0;   ///< number: the original game's value, 0 for none
    SettingPreview preview = SettingPreview::none;
    u32 index = 0;  ///< passed to field: the button of a binding row
    SettingPage page = SettingPage::gameplay;
    u32 step = 0;  ///< a number's change per left or right press
    NumberFormat format = NumberFormat::plain;
    const char *menuLabel = nullptr;  ///< upper case ASCII, at most 16 characters
    std::span<const char *const> menuValues = {};  ///< upper case ASCII per choice; a flag's are OFF, ON
    MenuText help = {};
    std::span<const MenuText> valueHelp = {};  ///< per choice, or per number from 0; none for the other types
    /// False when the value has no effect, as another setting's value leaves it unused (the row draws grey).
    bool (*isUsed)(const Config &config) = nullptr;
    /// The value in effect while isUsed is false, which the row shows; null shows the stored value.
    u32 (*getUnusedValue)(const Config &config) = nullptr;
    /// Changes other settings so this one is used, starting from the values shown; null leaves an unused row fixed.
    void (*makeUsed)(Config &config) = nullptr;
    /// The Config field: bool (flag), u32 (number), an enum with u8 values (choice), std::string (text) or
    /// std::vector<std::string> (list).
    void *(*field)(Config &config, u32 index);
};

std::span<const Setting> getSettings();
const Setting *findSetting(std::string_view key);
/// A number's lowest value: 0 when it has a zero name (auto), else its minimum.
inline u32 getLowest(const Setting &setting) { return setting.zeroName ? 0 : setting.minimum; }
/// Whether `value` (a flag's 0 or 1, a choice's index, a number) is the original game's.
bool isOriginalValue(const Setting &setting, u32 value);
/// The help of `value` with the original mark after it; the settings file uses the English.
std::string getValueHelp(const Setting &setting, u32 value, bool japanese);

inline constexpr const char *presetNames[] = {"vanilla+", "original"};
/// Whether a preset sets this setting: the Gameplay, Difficulty and Render pages, V-Sync, integer scaling,
/// brightness, overscan crop and rumble.
bool isPresetSetting(const Setting &setting);
/// Sets every preset setting to the preset's value.
void applyPreset(Config &config, Preset preset);
/// The preset whose values config has, none when it has others.
std::optional<Preset> findPreset(const Config &config);

/// Sets a setting from text (command line): true/false, a decimal, a choice name, text, or a comma-separated list.
/// @return an error message, empty on success
std::string setSetting(Config &config, const Setting &setting, std::string_view text);
/// The value as the settings file writes it.
std::string formatSettingValue(const Config &config, const Setting &setting);
/// A flag (0 or 1), choice (its index) or number; 0 for text and list.
u32 getSettingNumber(const Config &config, const Setting &setting);
/// Whether the options screen shows the unused setting's value in effect instead of the stored one.
bool isShowingUnusedValue(const Config &config, const Setting &setting);
/// The number the options screen shows: the value in effect while unused, else the stored one.
u32 getShownNumber(const Config &config, const Setting &setting);
/// A number's next value `delta` (-1 or 1) steps from `value`: the next stop, or `step` on, kept in its range.
u32 stepSettingNumber(const Setting &setting, u32 value, s32 delta);
/// Sets a flag, choice (index) or number, clamped to its range; text and list are left as they are.
void setSettingNumber(Config &config, const Setting &setting, u32 value);
/// Copies one setting's value.
void copySettingValue(Config &to, const Config &from, const Setting &setting);

/// Reads a settings file into config; unknown keys are logged and kept in config.settingsUnknown, values outside a
/// range are clamped. @return an error message, empty on success (a missing file is no error)
std::string readSettingsFile(const std::string &path, Config &config);
/// The settings file text: every setting with its description as comments, then the unknown keys.
std::string formatSettingsFile(const Config &config);
/// Writes formatSettingsFile through a temporary file. @return an error message, empty on success
std::string writeSettingsFile(const std::string &path, const Config &config);
/// Writes the defaults when path is not empty and has no file, so players find every setting with its description;
/// command-line values are never written. @return an error message, empty on success
std::string createSettingsFile(const std::string &path);
}
