// The options screen's port pages (include/options.h): rows from the settings table, edited live, written to the
// settings file when the screen closes.
#include "options.h"
#include "bug.h"
#include "font.h"
#include "game.h"
#include "log.h"
#include "play.h"
#include "refresh.h"
#include "rumble.h"
#include "runtime.h"
#include <algorithm>
#include <cstring>

namespace smt {
namespace {
// cfgReadPad's button and direction values: pad bits 12-15 and 4-7.
enum class CfgButton : s32 { circle = 13, cross = 14, square = 15 };
enum class CfgDir : s32 { up = 4, right = 5, down = 6, left = 7 };
// cfgProc's sndPlaySeq ids.
constexpr u8 soundMove = 1, soundCross = 3;
constexpr u32 answerYes = 0, answerNo = 1;
constexpr u32 helpLineChars = OPTIONS_HELP_LINE_SIZE - 1;
// Value column: 144 px of 8 px characters.
constexpr u32 valueColumnChars = 18;
constexpr char32_t upMarkChar = U'▲', downMarkChar = U'▼';
// By internal scale: the display height it suits.
constexpr const char *resolutionNames[] = {"", "240P", "480P", "720P", "1080P", "1200P", "1440P", "1680P", "4K"};

bool isButton(s32 button, CfgButton which) { return button == static_cast<s32>(which); }
bool isDir(s32 dir, CfgDir which) { return dir == static_cast<s32>(which); }

// Copies text into an ASCII mode 2 field: upper case, characters outside the font as '?', cut to the field.
template <std::size_t N>
void setMenuText(char (&field)[N], std::string_view text) {
    std::size_t length = 0;
    for (; length < text.size() && length + 1 < N; length++) {
        const char c = text[length] >= 'a' && text[length] <= 'z' ? static_cast<char>(text[length] - 'a' + 'A') : text[length];
        field[length] = c >= 0x20 && c <= 0x5F ? c : '?';
    }
    field[length] = '\0';
}

// Encodes Japanese help into large font codes; empty when a glyph is missing.
void setLargeText(u16 (&codes)[OPTIONS_HELP_SIZE], const char *text) {
    u32 missing = 0;
    const u32 count = text ? encodeLargeText(text, codes, OPTIONS_HELP_SIZE - 1, &missing) : 0;
    if (text && count == 0)
        logWarning("%s: U+%04X of \"%s\" is not in the large font", __func__, missing, text);
    codes[count] = 0;
}

// Word wraps text into lines from `line`; returns the line after the last one used.
u32 wrapHelp(OptionsView &view, u32 line, std::string_view text) {
    std::size_t used = 0;
    bool started = false;
    for (std::size_t start = 0; start < text.size() && line < OPTIONS_HELP_LINES;) {
        std::size_t end = text.find(' ', start);
        if (end == std::string_view::npos)
            end = text.size();
        const std::string_view word = text.substr(start, std::min<std::size_t>(end - start, helpLineChars));
        if (started && used + 1 + word.size() > helpLineChars) {
            if (++line == OPTIONS_HELP_LINES)
                break;
            used = 0;
        }
        char *out = view.helpLines[line];
        if (used > 0)
            out[used++] = ' ';
        std::memcpy(out + used, word.data(), word.size());
        used += word.size();
        out[used] = '\0';
        started = true;
        start = end + 1;
    }
    return started ? line + 1 : line;
}

std::string getUpperCase(std::string_view text) {
    std::string upper(text);
    for (char &c : upper)
        if (c >= 'a' && c <= 'z')
            c = static_cast<char>(c - 'a' + 'A');
    return upper;
}

std::string formatNumber(u32 value, NumberFormat format) {
    switch (format) {
    case NumberFormat::percent: return std::to_string(value) + "%";
    case NumberFormat::times: return "X" + std::to_string(value);
    case NumberFormat::resolution: return "X" + std::to_string(value) + " " + resolutionNames[std::min<u32>(value, std::size(resolutionNames) - 1)];
    default: return std::to_string(value);
    }
}

// The value column of a setting row: up to 3 values side by side when they fit, else the value as < NAME >.
void setSettingValues(const Config &config, const Setting &setting, OptionsViewRow &row) {
    const u32 value = getShownNumber(config, setting);
    switch (setting.type) {
    case SettingType::flag:
    case SettingType::choice: {
        const std::size_t count = setting.menuValues.size();
        const bool sideBySide = count <= OPTIONS_SHOWN_VALUES && std::ranges::all_of(setting.menuValues,
            [&](const char *name) { return std::strlen(name) <= valueColumnChars / count; });
        if (sideBySide) {
            for (std::size_t i = 0; i < count; i++)
                setMenuText(row.values[i], setting.menuValues[i]);
            row.valueCount = static_cast<u8>(count);
            row.chosen = static_cast<u8>(value);
            return;
        }
        setMenuText(row.values[0], std::string("< ") + setting.menuValues[value] + " >");
        break;
    }
    case SettingType::number:
        setMenuText(row.values[0], "< " + (setting.zeroName && value == 0 ? getUpperCase(setting.zeroName)
            : formatNumber(value, setting.format)) + " >");
        break;
    case SettingType::text: {
        const std::string text = *static_cast<const std::string *>(setting.field(const_cast<Config &>(config), setting.index));
        setMenuText(row.values[0], text.empty() ? "DEFAULT" : text);
        break;
    }
    case SettingType::list: {
        const auto &items = *static_cast<const std::vector<std::string> *>(setting.field(const_cast<Config &>(config), setting.index));
        setMenuText(row.values[0], std::to_string(items.size()));
        break;
    }
    }
    row.valueCount = 1;
    row.chosen = 0;
}

// Sets every setting `rows` (or the whole table) holds to its default; records the ones that change.
void resetSettings(Config &config, std::span<const OptionsRow> rows, bool all, std::vector<const Setting *> &changed) {
    const Config defaults;
    const auto reset = [&](const Setting &setting) {
        if (formatSettingValue(config, setting) == formatSettingValue(defaults, setting))
            return;
        copySettingValue(config, defaults, setting);
        changed.push_back(&setting);
    };
    if (all) {
        for (const Setting &setting : getSettings())
            reset(setting);
        return;
    }
    for (const OptionsRow &row : rows)
        if (row.kind == OptionsRowKind::setting)
            reset(*row.setting);
}

// With V-Sync, FPS caps that are not a whole number of refreshes are stepped over; none left keeps the value.
u32 stepNumber(Config &config, const Setting &setting, u32 value, s32 delta, double refreshRate) {
    u32 next = stepSettingNumber(setting, value, delta);
    if (setting.field(config, 0) != &config.display.fpsCap || !config.display.vsync || refreshRate <= 0)
        return next;
    for (u32 last = value; !isEvenCap(next, refreshRate); next = stepSettingNumber(setting, next, delta)) {
        if (next == last)
            return value;
        last = next;
    }
    return next;
}
}

std::vector<OptionsRow> getOptionsRows(SettingPage page) {
    std::vector<OptionsRow> rows;
    for (const Setting &setting : getSettings())
        if (setting.page == page && setting.menuLabel)
            rows.push_back({OptionsRowKind::setting, &setting});
    if (page == SettingPage{})
        rows.insert(rows.begin(), {OptionsRowKind::preset});
    rows.push_back({OptionsRowKind::pageDefaults});
    if (page == SettingPage{})
        rows.push_back({OptionsRowKind::allDefaults});
    return rows;
}

void OptionsScreen::open(const Config &settings, bool withConfigPage, MenuLanguage menuLanguage) {
    isOpen = true;
    config = settings;
    opened = settings;
    language = menuLanguage;
    configPage = withConfigPage;
    page = configPage ? OPTIONS_PAGE_CONFIG : 1;
    rows = page == OPTIONS_PAGE_CONFIG ? std::vector<OptionsRow>() : getOptionsRows(SettingPage{});
    cursor = top = 0;
    asking = false;
    changed.clear();
}

void OptionsScreen::update(s32 button, s32 dir, s32 pageStep, OptionsView &view) {
    view = OptionsView{};
    changed.clear();
    const bool switchPage = pageStep != 0 && !asking;
    if (switchPage) {
        const u32 first = configPage ? OPTIONS_PAGE_CONFIG : 1;
        const u32 count = settingPageCount + 1 - first;
        page = first + (page - first + count + static_cast<u32>(pageStep)) % count;
        rows = page == OPTIONS_PAGE_CONFIG ? std::vector<OptionsRow>() : getOptionsRows(static_cast<SettingPage>(page - 1));
        cursor = top = 0;
    }
    const u32 exitRow = static_cast<u32>(rows.size());
    const bool edit = !switchPage && page != OPTIONS_PAGE_CONFIG;
    if (edit && asking) {
        if (isDir(dir, CfgDir::left) || isDir(dir, CfgDir::right)) {
            answer ^= 1;
            view.sound = soundMove;
        } else if (isButton(button, CfgButton::circle)) {
            if (answer == answerYes)
                resetSettings(config, rows, rows[cursor].kind == OptionsRowKind::allDefaults, changed);
            asking = false;
            view.sound = soundMove;
        } else if (isButton(button, CfgButton::cross) || isButton(button, CfgButton::square)) {
            asking = false;
            view.sound = soundCross;
        }
    } else if (edit) {
        const s32 delta = isDir(dir, CfgDir::left) ? -1 : isDir(dir, CfgDir::right) || isButton(button, CfgButton::circle) ? 1 : 0;
        if (isDir(dir, CfgDir::up)) {
            cursor = cursor == 0 ? exitRow : cursor - 1;
            view.sound = soundMove;
        } else if (isDir(dir, CfgDir::down)) {
            cursor = cursor == exitRow ? 0 : cursor + 1;
            view.sound = soundMove;
        } else if (delta != 0 && cursor < exitRow && rows[cursor].kind == OptionsRowKind::preset) {
            const std::optional<Preset> current = findPreset(config);
            const u32 count = static_cast<u32>(std::size(presetValues));
            const u32 next = current ? (static_cast<u32>(*current) + count + static_cast<u32>(delta)) % count
                                     : (delta > 0 ? 0 : count - 1);
            const Config before = config;
            applyPreset(config, static_cast<Preset>(next));
            for (const Setting &setting : getSettings())
                if (formatSettingValue(config, setting) != formatSettingValue(before, setting))
                    changed.push_back(&setting);
            view.sound = soundMove;
        } else if (delta != 0 && cursor < exitRow && rows[cursor].kind != OptionsRowKind::setting) {
            if (isButton(button, CfgButton::circle)) {
                asking = true;
                answer = answerNo;
                view.sound = soundMove;
            }
        } else if (delta != 0 && cursor < exitRow &&
            (!isShowingUnusedValue(config, *rows[cursor].setting) || rows[cursor].setting->makeUsed)) {
            const Setting &setting = *rows[cursor].setting;
            if (isShowingUnusedValue(config, setting)) {
                const Config before = config;
                setting.makeUsed(config);
                for (const Setting &other : getSettings())
                    if (formatSettingValue(config, other) != formatSettingValue(before, other))
                        changed.push_back(&other);
            }
            const u32 value = getSettingNumber(config, setting);
            switch (setting.type) {
            case SettingType::flag: setSettingNumber(config, setting, !value); break;
            case SettingType::choice: {
                const u32 count = static_cast<u32>(setting.choices.size());
                setSettingNumber(config, setting, (value + count + static_cast<u32>(delta)) % count);
                break;
            }
            case SettingType::number:
                if (!isButton(button, CfgButton::circle))
                    setSettingNumber(config, setting, stepNumber(config, setting, value, delta, refreshRate));
                break;
            default: break;
            }
            if (getSettingNumber(config, setting) != value) {
                changed.push_back(&setting);
                view.sound = soundMove;
            }
        }
        if (isButton(button, CfgButton::circle) && cursor == exitRow)
            view.close = OPTIONS_CLOSE_SAVE;
        if (isButton(button, CfgButton::square))
            view.close = OPTIONS_CLOSE_CANCEL;
        if (isButton(button, CfgButton::cross)) {
            cursor = exitRow;
            view.sound = soundCross;
        }
        if (cursor < exitRow && cursor < top)
            top = cursor;
        if (cursor < exitRow && cursor >= top + OPTIONS_SHOWN_ROWS)
            top = cursor + 1 - OPTIONS_SHOWN_ROWS;
    }

    view.page = page;
    view.language = static_cast<u8>(language);
    if (page == OPTIONS_PAGE_CONFIG)
        return;
    setMenuText(view.name, settingPageNames[page - 1]);
    const u32 shown = std::min<u32>(OPTIONS_SHOWN_ROWS, exitRow - top);
    view.rowCount = static_cast<u8>(shown);
    view.cursor = static_cast<u8>(cursor == exitRow ? OPTIONS_SHOWN_ROWS : cursor - top);
    for (u32 i = 0; i < shown; i++) {
        const OptionsRow &row = rows[top + i];
        OptionsViewRow &out = view.rows[i];
        out.chosen = OPTIONS_NONE;
        if (row.kind == OptionsRowKind::setting) {
            setMenuText(out.label, row.setting->menuLabel);
            setSettingValues(config, *row.setting, out);
            out.unused = row.setting->isUsed && !row.setting->isUsed(config);
            continue;
        }
        if (row.kind == OptionsRowKind::preset) {
            setMenuText(out.label, presetLabel);
            for (u32 v = 0; v < std::size(presetValues); v++)
                setMenuText(out.values[v], presetValues[v]);
            out.valueCount = static_cast<u8>(std::size(presetValues));
            const std::optional<Preset> current = findPreset(config);
            out.chosen = current ? static_cast<u8>(*current) : OPTIONS_NONE;
            continue;
        }
        setMenuText(out.label, row.kind == OptionsRowKind::allDefaults ? allDefaultsLabel : defaultsLabel);
        if (asking && top + i == cursor) {
            for (u32 v = 0; v < std::size(defaultsValues); v++)
                setMenuText(out.values[v], defaultsValues[v]);
            out.valueCount = static_cast<u8>(std::size(defaultsValues));
            out.chosen = static_cast<u8>(answer);
        }
    }
    if (top > 0)
        view.upMark[0] = getLargeFontCode(upMarkChar);
    if (top + OPTIONS_SHOWN_ROWS < exitRow)
        view.downMark[0] = getLargeFontCode(downMarkChar);

    MenuText help = {};
    std::string valueHelp;
    const bool japanese = language == MenuLanguage::ja;
    if (cursor == exitRow) {
        view.exitHelp = japanese;
        help = {exitHelpEnglish, nullptr};
    } else if (const OptionsRow &row = rows[cursor]; row.kind == OptionsRowKind::setting) {
        help = row.setting->help;
        valueHelp = getValueHelp(*row.setting, getShownNumber(config, *row.setting), japanese);
    } else if (row.kind == OptionsRowKind::preset) {
        help = presetHelp;
        if (const std::optional<Preset> current = findPreset(config)) {
            const MenuText &text = presetValueHelp[static_cast<u32>(*current)];
            valueHelp = japanese ? text.ja : text.en;
        }
    } else {
        const bool all = row.kind == OptionsRowKind::allDefaults;
        help = asking ? (all ? allDefaultsQuestion : defaultsQuestion) : (all ? allDefaultsHelp : defaultsHelp);
    }
    if (japanese) {
        setLargeText(view.help, help.ja);
        setLargeText(view.valueHelp, valueHelp.empty() ? nullptr : valueHelp.c_str());
    } else {
        const u32 line = wrapHelp(view, 0, help.en ? help.en : "");
        wrapHelp(view, line, valueHelp);
    }
}

void OptionsScreen::setMessageSpeed(bool quick) {
    const Setting *setting = findSetting("play.text_speed");
    const u32 value = static_cast<u32>(quick ? TextSpeed::fast : TextSpeed::normal);
    if (getSettingNumber(config, *setting) == value)
        return;
    setSettingNumber(config, *setting, value);
    changed.push_back(setting);
}

s32 OptionsScreen::getCursorValue() const {
    if (page == OPTIONS_PAGE_CONFIG || cursor >= rows.size())
        return -1;
    if (asking)
        return static_cast<s32>(answer);
    const OptionsRow &row = rows[cursor];
    if (row.kind == OptionsRowKind::preset) {
        const std::optional<Preset> current = findPreset(config);
        return current ? static_cast<s32>(*current) : -1;
    }
    return row.kind == OptionsRowKind::setting ? static_cast<s32>(getShownNumber(config, *row.setting)) : -1;
}

std::vector<const Setting *> OptionsScreen::getChangedSinceOpen() const {
    std::vector<const Setting *> out;
    for (const Setting &setting : getSettings())
        if (formatSettingValue(config, setting) != formatSettingValue(opened, setting))
            out.push_back(&setting);
    return out;
}

namespace {
// The game thread's screen; the game's CONFIG task reaches it through the smt*Options calls.
OptionsScreen screen;

// The game thread applies its part of `settings` at once, the window thread the window's and audio's at its next event.
void applySettings(Runtime &runtime, const Config &settings) {
    runtime.currentSettings.menuChanged.store(true);
    applyBugSettings(settings.play);
    applyPlaySettings(settings.play);
    applyOverscanCrop(settings.display.overscanCrop);
    applyRumbleSettings(settings.input);
    runtime.renderer.requestSettings(settings.render);
}

// Hands the settings the screen changed to the runtime.
void applyChangedSettings(Runtime &runtime) {
    if (screen.changed.empty())
        return;
    Config settings;
    {
        std::lock_guard hold(runtime.currentSettings.lock);
        for (const Setting *setting : screen.changed) {
            copySettingValue(runtime.currentSettings.config, screen.config, *setting);
            logInfo("options: %s = %s", setting->key, formatSettingValue(screen.config, *setting).c_str());
        }
        settings = runtime.currentSettings.config;
    }
    applySettings(runtime, settings);
    screen.changed.clear();
}
}

bool isOptionsOpen() { return screen.isOpen; }

void writeSettings(Runtime &runtime, const Config &from, std::span<const Setting *const> changed, const char *by) {
    const std::string &path = runtime.config.settingsFile;
    if (path.empty() || changed.empty())
        return;
    Config file;
    if (const std::string error = readSettingsFile(path, file); !error.empty()) {
        logWarning("%s: %s; the %s change is not saved", __func__, error.c_str(), by);
        return;
    }
    for (const Setting *setting : changed)
        copySettingValue(file, from, *setting);
    std::lock_guard hold(runtime.currentSettings.lock);
    if (const std::string error = writeSettingsFile(path, file); !error.empty()) {
        logWarning("%s: %s", __func__, error.c_str());
        return;
    }
    std::error_code error;
    runtime.currentSettings.written = std::filesystem::last_write_time(path, error);
    logInfo("%s: wrote %s", by, path.c_str());
}

ScreenMode toggleScreenMode(Runtime &runtime) {
    Config settings;
    {
        std::lock_guard hold(runtime.currentSettings.lock);
        Config &config = runtime.currentSettings.config;
        ScreenMode &mode = config.display.screenMode;
        mode = resolveScreenMode(mode, config.headless) == ScreenMode::windowed ? ScreenMode::borderless
                                                                               : ScreenMode::windowed;
        settings = runtime.currentSettings.config;
    }
    runtime.currentSettings.menuChanged.store(true);
    const Setting *setting = findSetting("display.screen_mode");
    logInfo("%s: %s = %s", __func__, setting->key, formatSettingValue(settings, *setting).c_str());
    const Setting *const changed[] = {setting};
    writeSettings(runtime, settings, changed, "screen mode");
    return settings.display.screenMode;
}
}

using namespace smt;

extern "C" u32 smtOpenOptions(u32 withConfigPage) {
    Runtime &runtime = getRuntime();
    Config settings;
    {
        std::lock_guard hold(runtime.currentSettings.lock);
        settings = runtime.currentSettings.config;
    }
    screen.open(settings, withConfigPage != 0, smtEnglishText ? MenuLanguage::en : MenuLanguage::ja);
    screen.refreshRate = runtime.display.refreshRate.load();
    return 1;
}

extern "C" void smtUpdateOptions(s32 button, s32 dir, s32 pageStep, u32 view) {
    screen.update(button, dir, pageStep, *reinterpret_cast<OptionsView *>(static_cast<uintptr_t>(view)));
    applyChangedSettings(getRuntime());
}

extern "C" void smtSetMessageSpeed(u32 quick) {
    screen.setMessageSpeed(quick != 0);
    applyChangedSettings(getRuntime());
}

/// The screen closes: the settings file gets the rows changed since it opened.
extern "C" void smtCloseOptions(void) {
    screen.isOpen = false;
    const std::vector<const Setting *> changed = screen.getChangedSinceOpen();
    if (!changed.empty())
        writeSettings(getRuntime(), screen.config, changed, "options");
}

extern "C" void smtToggleScreenMode(void) { toggleScreenMode(getRuntime()); }

/// Sets a setting from "KEY VALUE" and applies it as the options screen does, without writing the settings file.
extern "C" u32 smtSetSetting(const char *text) {
    const std::string_view line = text;
    const std::size_t space = line.find(' ');
    const Setting *setting = space == std::string_view::npos ? nullptr : findSetting(line.substr(0, space));
    if (!setting)
        return 0;
    Runtime &runtime = getRuntime();
    Config settings;
    {
        std::lock_guard hold(runtime.currentSettings.lock);
        settings = runtime.currentSettings.config;
        if (const std::string error = setSetting(settings, *setting, line.substr(space + 1)); !error.empty()) {
            logWarning("%s: %s", __func__, error.c_str());
            return 0;
        }
        runtime.currentSettings.config = settings;
    }
    if (screen.isOpen)
        copySettingValue(screen.config, settings, *setting);
    logInfo("%s: %s = %s", __func__, setting->key, formatSettingValue(settings, *setting).c_str());
    applySettings(runtime, settings);
    return 1;
}

extern "C" s32 smtGetOptionsPage(void) { return static_cast<s32>(screen.page); }

extern "C" s32 smtGetOptionsRow(void) { return static_cast<s32>(screen.cursor); }

extern "C" s32 smtGetOptionsValue(void) { return screen.getCursorValue(); }
