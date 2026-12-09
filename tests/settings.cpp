#include "font.h"
#include "settings.h"
#include <doctest.h>
#include <format>
#include <string>

using namespace smt;

namespace {
// The help box: 22 large font characters a line in Japanese, 33 ASCII mode 0 characters in English.
constexpr u32 jaLineChars = 22, jaLines = 4;
constexpr u32 enLineChars = 33, enLines = 3;
// Mode 2 rows: the label from x 27 to the value column at 160, values in 72 px columns or one < NAME > in 144 px.
constexpr u32 labelChars = 16, columnChars = 9, wideValueChars = 18 - 4;

// Glyph codes of text, checked to encode completely.
u32 countJapanese(const char *text) {
    u16 codes[256];
    u32 missing = 0;
    const u32 count = encodeLargeText(text, codes, std::size(codes), &missing);
    CAPTURE(text);
    CHECK_MESSAGE(count != 0, std::format("missing U+{:04X}", missing));
    return count;
}

u32 countJapaneseLines(const char *text) { return (countJapanese(text) + jaLineChars - 1) / jaLineChars; }

// Lines of text word wrapped at enLineChars.
u32 countEnglishLines(std::string_view text) {
    u32 lines = 0, used = 0;
    for (size_t start = 0; start < text.size();) {
        size_t end = text.find(' ', start);
        if (end == std::string_view::npos)
            end = text.size();
        const u32 word = static_cast<u32>(end - start);
        CHECK(word <= enLineChars);
        if (used == 0 || used + 1 + word > enLineChars) {
            lines++;
            used = word;
        } else {
            used += 1 + word;
        }
        start = end + 1;
    }
    return lines;
}

bool isMenuAscii(std::string_view text) {
    for (const char c : text)
        if (c < 0x20 || c > 0x5F)
            return false;
    return true;
}
}

TEST_CASE("every setting but the debug group has menu text on a page") {
    for (const Setting &setting : getSettings()) {
        CAPTURE(std::string_view(setting.key));
        if (std::string_view(setting.key).starts_with("debug."))
            continue;
        REQUIRE(setting.menuLabel != nullptr);
        CHECK(static_cast<u32>(setting.page) < settingPageCount);
        CHECK(std::string_view(setting.menuLabel).size() <= labelChars);
        CHECK(isMenuAscii(setting.menuLabel));
        REQUIRE(setting.help.en != nullptr);
        REQUIRE(setting.help.ja != nullptr);
        if (setting.type == SettingType::choice) {
            CHECK(setting.menuValues.size() == setting.choices.size());
            CHECK(setting.valueHelp.size() == setting.choices.size());
        } else if (setting.type == SettingType::flag) {
            CHECK(setting.menuValues.size() == 2);
            CHECK(setting.valueHelp.empty());
        } else if (setting.type == SettingType::number) {
            CHECK(setting.menuValues.empty());
            CHECK((setting.valueHelp.empty() || setting.valueHelp.size() == setting.maximum + 1));
        } else {
            CHECK(setting.menuValues.empty());
            CHECK(setting.valueHelp.empty());
        }
        if (setting.type == SettingType::number) {
            REQUIRE(setting.step > 0);
            CHECK((setting.maximum - setting.minimum) % setting.step == 0);
        } else {
            CHECK(setting.step == 0);
            CHECK(setting.format == NumberFormat::plain);
        }
    }
}

TEST_CASE("menu labels and values fit their columns") {
    for (const char *name : settingPageNames) {
        CHECK(std::string_view(name).size() <= labelChars);
        CHECK(isMenuAscii(name));
    }
    CHECK(isMenuAscii(defaultsLabel));
    for (const char *value : defaultsValues)
        CHECK(std::string_view(value).size() <= columnChars);
    for (const Setting &setting : getSettings()) {
        CAPTURE(std::string_view(setting.key));
        if (std::string_view(setting.key).starts_with("debug."))
            continue;
        // Up to 3 values of at most 9 characters show side by side, others one at a time as < NAME >: both fit when
        // every value fits < NAME >.
        for (const char *value : setting.menuValues) {
            CAPTURE(value);
            CHECK(isMenuAscii(value));
            CHECK(std::string_view(value).size() <= wideValueChars);
        }
    }
}

TEST_CASE("help texts encode in the large font and fit the help box") {
    for (const MenuText &text : {defaultsHelp, defaultsQuestion, allDefaultsHelp, allDefaultsQuestion, presetHelp}) {
        CHECK(countJapaneseLines(text.ja) <= jaLines);
        CHECK(countEnglishLines(text.en) <= enLines);
    }
    for (const MenuText &value : presetValueHelp) {
        CHECK(countJapaneseLines(presetHelp.ja) + countJapaneseLines(value.ja) <= jaLines);
        CHECK(countEnglishLines(presetHelp.en) + countEnglishLines(value.en) <= enLines);
    }
    for (const Setting &setting : getSettings()) {
        CAPTURE(std::string_view(setting.key));
        if (std::string_view(setting.key).starts_with("debug."))
            continue;
        const u32 jaHelp = countJapaneseLines(setting.help.ja);
        const u32 enHelp = countEnglishLines(setting.help.en);
        CHECK(jaHelp <= jaLines);
        CHECK(enHelp <= enLines);
        // The focused value's help, with the original mark, starts on a new line below the setting's.
        u32 first = 0, last = 1, step = 1;
        if (setting.type == SettingType::choice)
            last = static_cast<u32>(setting.choices.size()) - 1;
        else if (setting.type == SettingType::number)
            first = setting.minimum, last = setting.maximum, step = setting.step;
        else if (setting.type != SettingType::flag)
            continue;
        for (u32 value = first; value <= last; value += step) {
            const std::string ja = getValueHelp(setting, value, true);
            const std::string en = getValueHelp(setting, value, false);
            CAPTURE(en);
            if (!ja.empty())
                CHECK(jaHelp + countJapaneseLines(ja.c_str()) <= jaLines);
            CHECK(enHelp + countEnglishLines(en) <= enLines);
        }
    }
}

TEST_CASE("every page has rows") {
    for (u32 page = 0; page < settingPageCount; page++) {
        CAPTURE(settingPageNames[page]);
        u32 rows = 0;
        for (const Setting &setting : getSettings())
            rows += setting.page == static_cast<SettingPage>(page) && setting.menuLabel;
        CHECK(rows > 0);
    }
}
