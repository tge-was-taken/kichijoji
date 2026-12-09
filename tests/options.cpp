#include "options.h"
#include <array>
#include <doctest.h>
#include <string>
#include <vector>

using namespace smt;

namespace {
constexpr s32 none = -1, circle = 13, cross = 14, square = 15;
constexpr s32 up = 4, right = 5, down = 6, left = 7;
constexpr u32 playPage = 1 + static_cast<u32>(SettingPage::gameplay);
constexpr u32 difficultyPage = 1 + static_cast<u32>(SettingPage::difficulty);
constexpr u32 lastPage = settingPageCount;

OptionsView press(OptionsScreen &screen, s32 button, s32 dir = none, s32 pageStep = 0) {
    OptionsView view;
    screen.update(button, dir, pageStep, view);
    return view;
}

// Opens on a port page, the CONFIG page skipped.
OptionsScreen openPage(u32 page, const Config &config = {}, MenuLanguage language = MenuLanguage::ja) {
    OptionsScreen screen;
    screen.open(config, false, language);
    while (screen.page != page)
        press(screen, none, none, 1);
    return screen;
}

u32 findRow(const OptionsScreen &screen, std::string_view key) {
    for (u32 i = 0; i < screen.rows.size(); i++)
        if (screen.rows[i].setting && screen.rows[i].setting->key == key)
            return i;
    FAIL("no row ", key);
    return 0;
}

u32 findRow(const OptionsScreen &screen, OptionsRowKind kind) {
    for (u32 i = 0; i < screen.rows.size(); i++)
        if (screen.rows[i].kind == kind)
            return i;
    FAIL("no row of kind ", static_cast<u32>(kind));
    return 0;
}

void moveTo(OptionsScreen &screen, u32 row) {
    while (screen.cursor != row)
        press(screen, none, down);
}

std::string joinWords(std::string_view text) {
    std::string out;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find(' ', start);
        if (end == std::string_view::npos)
            end = text.size();
        if (end > start)
            out += (out.empty() ? "" : " ") + std::string(text.substr(start, end - start));
        start = end + 1;
    }
    return out;
}
}

TEST_CASE("each port page ends with DEFAULTS, the first starts with PRESET and ends with ALL DEFAULTS") {
    for (u32 page = 0; page < settingPageCount; page++) {
        CAPTURE(std::string_view(settingPageNames[page]));
        const std::vector<OptionsRow> rows = getOptionsRows(static_cast<SettingPage>(page));
        u32 settings = 0;
        for (const Setting &setting : getSettings())
            settings += setting.page == static_cast<SettingPage>(page) && setting.menuLabel;
        const u32 first = page == 0 ? 1 : 0;
        REQUIRE(rows.size() == settings + 1 + 2 * first);
        if (first)
            CHECK(rows.front().kind == OptionsRowKind::preset);
        CHECK(rows[first + settings].kind == OptionsRowKind::pageDefaults);
        if (first)
            CHECK(rows.back().kind == OptionsRowKind::allDefaults);
        for (u32 i = first; i < first + settings; i++)
            CHECK(rows[i].setting->page == static_cast<SettingPage>(page));
    }
}

TEST_CASE("L1 and R1 cycle the pages") {
    OptionsScreen screen;
    screen.open({}, true, MenuLanguage::ja);
    CHECK(screen.page == OPTIONS_PAGE_CONFIG);
    CHECK(press(screen, none, none, 1).page == playPage);
    CHECK(press(screen, none, none, -1).page == OPTIONS_PAGE_CONFIG);
    CHECK(press(screen, none, none, -1).page == lastPage);
    CHECK(press(screen, none, none, 1).page == OPTIONS_PAGE_CONFIG);

    screen.open({}, false, MenuLanguage::ja);
    CHECK(screen.page == playPage);
    CHECK(press(screen, none, none, -1).page == lastPage);
    CHECK(press(screen, none, none, 1).page == playPage);
}

TEST_CASE("the cursor wraps through EXIT and scrolls") {
    OptionsScreen screen = openPage(playPage);
    const u32 exitRow = static_cast<u32>(screen.rows.size());
    REQUIRE(exitRow > OPTIONS_SHOWN_ROWS);
    OptionsView view = press(screen, none, up);
    CHECK(screen.cursor == exitRow);
    CHECK(view.cursor == OPTIONS_SHOWN_ROWS);
    CHECK(view.sound != 0);
    press(screen, none, down);
    CHECK(screen.cursor == 0);

    view = press(screen, none);
    CHECK(view.rowCount == OPTIONS_SHOWN_ROWS);
    CHECK(view.upMark[0] == 0);
    CHECK(view.downMark[0] != 0);
    moveTo(screen, exitRow - 1);
    view = press(screen, none);
    CHECK(screen.top == exitRow - OPTIONS_SHOWN_ROWS);
    CHECK(view.cursor == OPTIONS_SHOWN_ROWS - 1);
    CHECK(view.upMark[0] != 0);
    CHECK(view.downMark[0] == 0);
    CHECK(std::string(view.rows[view.cursor].label) == allDefaultsLabel);
    view = press(screen, none, up);
    CHECK(view.cursor == OPTIONS_SHOWN_ROWS - 2);
    CHECK(screen.top == exitRow - OPTIONS_SHOWN_ROWS);

    press(screen, cross);
    CHECK(screen.cursor == exitRow);
    CHECK(press(screen, circle).close == OPTIONS_CLOSE_SAVE);
    CHECK(press(screen, square).close == OPTIONS_CLOSE_CANCEL);
    moveTo(screen, 0);
    CHECK(press(screen, square).close == OPTIONS_CLOSE_CANCEL);
}

TEST_CASE("choices wrap, numbers step and clamp, flags toggle") {
    OptionsScreen screen = openPage(playPage);
    moveTo(screen, findRow(screen, "play.text_speed"));
    OptionsView view = press(screen, none, left);
    CHECK(screen.config.play.textSpeed == TextSpeed::instant);
    REQUIRE(screen.changed.size() == 1);
    CHECK(screen.changed[0]->key == std::string_view("play.text_speed"));
    CHECK(view.sound != 0);
    press(screen, circle);
    CHECK(screen.config.play.textSpeed == TextSpeed::normal);
    press(screen, none, right);
    CHECK(screen.config.play.textSpeed == TextSpeed::fast);
    CHECK(screen.getCursorValue() == static_cast<s32>(TextSpeed::fast));

    Config custom;
    custom.play.difficulty = Difficulty::custom;
    screen = openPage(difficultyPage, custom);
    moveTo(screen, findRow(screen, "play.damage_taken"));
    press(screen, none, right);
    CHECK(screen.config.play.damageTaken == 110);
    press(screen, circle);
    CHECK(screen.config.play.damageTaken == 110);
    for (u32 i = 0; i < 20; i++)
        press(screen, none, right);
    CHECK(screen.config.play.damageTaken == 200);
    view = press(screen, none, right);
    CHECK(screen.changed.empty());
    CHECK(view.sound == 0);
    for (u32 i = 0; i < 20; i++)
        press(screen, none, left);
    CHECK(screen.config.play.damageTaken == 50);

    moveTo(screen, findRow(screen, "play.expert"));
    press(screen, none, left);
    CHECK(screen.config.play.expert);
    press(screen, circle);
    CHECK_FALSE(screen.config.play.expert);
}

TEST_CASE("a difficulty preset shows its values in the custom rows") {
    Config config;
    config.play.difficulty = Difficulty::custom;
    config.play.damageTaken = 150;
    config.play.damageDealt = 60;
    config.play.expGain = 200;
    config.play.moneyGain = 50;
    config.play.encounterRate = 120;
    config.play.expert = true;
    OptionsScreen screen = openPage(difficultyPage, config);
    const auto getShown = [&](const OptionsView &view, std::string_view key) {
        const OptionsViewRow &row = view.rows[findRow(screen, key)];
        return key == "play.expert" ? std::string(row.values[row.chosen]) : std::string(row.values[0]);
    };
    const auto checkRows = [&](const OptionsView &view, std::array<const char *, 6> want, bool unused) {
        const char *keys[] = {"play.expert", "play.damage_taken", "play.damage_dealt", "play.exp_gain",
            "play.money_gain", "play.encounter_rate"};
        for (u32 i = 0; i < std::size(keys); i++) {
            CAPTURE(keys[i]);
            CHECK(getShown(view, keys[i]) == want[i]);
            CHECK(view.rows[findRow(screen, keys[i])].unused == unused);
        }
    };
    OptionsView view = press(screen, none);
    checkRows(view, {"ON", "< 150% >", "< 60% >", "< 200% >", "< 50% >", "< 120% >"}, false);

    moveTo(screen, findRow(screen, "play.difficulty"));
    view = press(screen, none, right);
    CHECK(screen.config.play.difficulty == Difficulty::easy);
    checkRows(view, {"OFF", "< 75% >", "< 125% >", "< 150% >", "< 150% >", "< 75% >"}, true);
    view = press(screen, none, right);
    checkRows(view, {"OFF", "< 100% >", "< 100% >", "< 100% >", "< 100% >", "< 100% >"}, true);
    view = press(screen, none, right);
    CHECK(screen.config.play.difficulty == Difficulty::expert);
    checkRows(view, {"ON", "< 100% >", "< 100% >", "< 100% >", "< 100% >", "< 100% >"}, true);

    // Left or right on a custom row under a preset switches to custom, from the preset's values.
    moveTo(screen, findRow(screen, "play.damage_dealt"));
    screen.changed.clear();
    view = press(screen, none, right);
    CHECK(screen.config.play.difficulty == Difficulty::custom);
    CHECK(screen.config.play.damageDealt == 110);
    CHECK(screen.config.play.damageTaken == 100);
    CHECK(screen.config.play.expert == true);
    CHECK(screen.changed.size() >= 2);
    CHECK(view.sound != 0);
    checkRows(view, {"ON", "< 100% >", "< 110% >", "< 100% >", "< 100% >", "< 100% >"}, false);

    // From EASY the row steps from EASY's value.
    screen.config.play.difficulty = Difficulty::easy;
    moveTo(screen, findRow(screen, "play.exp_gain"));
    view = press(screen, none, left);
    CHECK(screen.config.play.difficulty == Difficulty::custom);
    CHECK(screen.config.play.expGain == 140);
    CHECK(screen.config.play.damageDealt == 125);
    CHECK(screen.config.play.expert == false);
}

TEST_CASE("DEFAULTS asks, YES resets the page and NO keeps it") {
    Config config;
    config.play.textSpeed = TextSpeed::fast;
    config.play.damageTaken = 150;
    OptionsScreen screen = openPage(playPage, config);
    const u32 defaults = findRow(screen, OptionsRowKind::pageDefaults);
    REQUIRE(screen.rows[defaults].kind == OptionsRowKind::pageDefaults);
    moveTo(screen, defaults);
    OptionsView view = press(screen, circle);
    CHECK(screen.asking);
    CHECK(screen.getCursorValue() == 1);
    const OptionsViewRow &row = view.rows[view.cursor];
    CHECK(row.valueCount == 2);
    CHECK(row.chosen == 1);
    CHECK(std::string(row.values[0]) == "YES");
    press(screen, circle);
    CHECK_FALSE(screen.asking);
    CHECK(screen.config.play.textSpeed == TextSpeed::fast);

    press(screen, circle);
    press(screen, cross);
    CHECK_FALSE(screen.asking);
    CHECK(screen.config.play.textSpeed == TextSpeed::fast);

    press(screen, circle);
    CHECK(press(screen, none, none, 1).page == playPage);
    press(screen, none, left);
    CHECK(screen.answer == 0);
    press(screen, circle);
    CHECK(screen.config.play.textSpeed == TextSpeed::normal);
    CHECK(screen.config.play.damageTaken == 150);
    REQUIRE(screen.changed.size() == 1);

    press(screen, none, down);
    REQUIRE(screen.rows[screen.cursor].kind == OptionsRowKind::allDefaults);
    press(screen, circle);
    press(screen, none, right);
    press(screen, circle);
    CHECK(screen.config.play.damageTaken == 100);
    CHECK(screen.getChangedSinceOpen().size() == 2);
}

TEST_CASE("values show side by side or as < NAME >") {
    Config config;
    config.play.textSpeed = TextSpeed::instant;
    OptionsScreen screen = openPage(playPage, config);
    OptionsView view = press(screen, none);
    const OptionsViewRow &battle = view.rows[findRow(screen, "play.battle_speed")];
    CHECK(battle.valueCount == 1);
    CHECK(std::string(battle.values[0]) == "< STANDARD >");
    // Three values fit side by side in 48 px columns of 6 characters; INSTANT does not.
    const OptionsViewRow &text = view.rows[findRow(screen, "play.text_speed")];
    CHECK(text.valueCount == 1);
    CHECK(std::string(text.values[0]) == "< INSTANT >");
    CHECK(std::string(text.label) == "TEXT SPEED");
    const OptionsViewRow &movement = view.rows[findRow(screen, "play.movement_speed")];
    CHECK(movement.valueCount == 2);
    CHECK(movement.chosen == 0);
    CHECK(std::string(movement.values[1]) == "FAST");
    CHECK(std::string(view.name) == "GAMEPLAY");

    screen = openPage(difficultyPage);
    view = press(screen, none);
    const OptionsViewRow &damage = view.rows[findRow(screen, "play.damage_taken")];
    CHECK(std::string(damage.values[0]) == "< 100% >");
    CHECK(damage.unused);
    CHECK_FALSE(view.rows[findRow(screen, "play.difficulty")].unused);
}

TEST_CASE("every row's help fills the view in both languages") {
    for (const MenuLanguage language : {MenuLanguage::ja, MenuLanguage::en}) {
        for (u32 page = playPage; page <= lastPage; page++) {
            OptionsScreen screen = openPage(page, {}, language);
            for (u32 row = 0; row <= screen.rows.size(); row++) {
                moveTo(screen, row);
                const OptionsView view = press(screen, none);
                CAPTURE(view.name);
                CAPTURE(row);
                CHECK(view.language == static_cast<u8>(language));
                if (language == MenuLanguage::ja) {
                    CHECK((view.help[0] != 0 || view.exitHelp));
                    continue;
                }
                std::string shown;
                for (const auto &line : view.helpLines) {
                    CHECK(std::string_view(line).size() <= 33);
                    shown += (shown.empty() || !line[0] ? "" : " ") + std::string(line);
                }
                std::string expected = exitHelpEnglish;
                if (row < screen.rows.size()) {
                    const OptionsRow &item = screen.rows[row];
                    if (item.kind == OptionsRowKind::allDefaults)
                        expected = allDefaultsHelp.en;
                    else if (item.kind == OptionsRowKind::pageDefaults)
                        expected = defaultsHelp.en;
                    else if (item.kind == OptionsRowKind::preset)
                        expected = std::string(presetHelp.en) + " " +
                            presetValueHelp[static_cast<u32>(*findPreset(screen.config))].en;
                    else {
                        expected = item.setting->help.en;
                        const std::string value =
                            getValueHelp(*item.setting, getSettingNumber(screen.config, *item.setting), false);
                        if (!value.empty())
                            expected += " " + value;
                    }
                }
                CHECK(shown == joinWords(expected));
            }
        }
    }
}

TEST_CASE("PRESET is the first row and sets every preset setting") {
    OptionsScreen screen = openPage(playPage);
    REQUIRE(screen.rows[0].kind == OptionsRowKind::preset);
    CHECK(findRow(screen, OptionsRowKind::preset) == 0);
    OptionsView view = press(screen, none);
    CHECK(std::string(view.rows[0].label) == presetLabel);
    CHECK(view.rows[0].chosen == static_cast<u8>(Preset::vanillaPlus));
    press(screen, none, right);
    CHECK(findPreset(screen.config) == Preset::original);
    CHECK_FALSE(screen.config.play.saveStates);
    CHECK_FALSE(screen.config.play.autosave);
    CHECK_FALSE(screen.config.play.defaultNames);
    CHECK_FALSE(screen.config.display.vsync);
    CHECK(screen.config.input.rumble == Rumble::off);
    moveTo(screen, findRow(screen, "play.text_speed"));
    press(screen, none, right);
    CHECK_FALSE(findPreset(screen.config));
    moveTo(screen, 0);
    press(screen, none, right);
    CHECK(findPreset(screen.config));
    for (u32 page = playPage + 1; page <= lastPage; page++) {
        press(screen, none, none, 1);
        for (const OptionsRow &row : screen.rows)
            CHECK(row.kind != OptionsRowKind::preset);
    }
}

TEST_CASE("MESSAGE SPEED sets text speed") {
    OptionsScreen screen;
    Config config;
    config.play.textSpeed = TextSpeed::instant;
    screen.open(config, true, MenuLanguage::ja);
    screen.setMessageSpeed(true);
    CHECK(screen.config.play.textSpeed == TextSpeed::fast);
    CHECK(screen.changed.size() == 1);
    screen.changed.clear();
    screen.setMessageSpeed(true);
    CHECK(screen.changed.empty());
    screen.setMessageSpeed(false);
    CHECK(screen.config.play.textSpeed == TextSpeed::normal);
    CHECK(screen.getChangedSinceOpen().size() == 1);
}

TEST_CASE("with V-Sync, FPS CAP steps only through caps the refresh rate shows evenly") {
    OptionsScreen screen = openPage(1 + static_cast<u32>(SettingPage::display));
    screen.refreshRate = 144;
    moveTo(screen, findRow(screen, "display.fps_cap"));
    std::vector<u32> caps;
    for (u32 i = 0; i < 6; i++) {
        press(screen, none, right);
        caps.push_back(screen.config.display.fpsCap);
    }
    CHECK(caps == std::vector<u32>{36, 48, 72, 144, 144, 144});
    press(screen, none, left);
    CHECK(screen.config.display.fpsCap == 72);
    screen.config.display.vsync = false;
    press(screen, none, right);
    CHECK(screen.config.display.fpsCap == 75);
}
