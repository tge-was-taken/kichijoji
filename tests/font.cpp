#include "font.h"
#include <doctest.h>

using namespace smt;

TEST_CASE("large font table maps known codes") {
    CHECK(getLargeFontChar(1) == U'あ');
    CHECK(getLargeFontChar(largeFontCodeCount) == U'×');
    CHECK(getLargeFontChar(0) == 0);
    CHECK(getLargeFontChar(largeFontCodeCount + 1) == 0);
    CHECK(getLargeFontCode(U'力') == 390);
    CHECK(getLargeFontCode(U'封') == 391);
    CHECK(getLargeFontCode(U'態') == 493);
    CHECK(getLargeFontCode(U'病') == 627);
    CHECK(getLargeFontCode(U'院') == 628);
    CHECK(getLargeFontCode(0) == 0);
    CHECK(getLargeFontCode(U'F') == 0);
}

TEST_CASE("large font table round trips every character") {
    for (u16 code = 1; code <= largeFontCodeCount; code++) {
        u32 character = getLargeFontChar(code);
        REQUIRE(character != 0);
        CHECK(getLargeFontChar(getLargeFontCode(character)) == character);
    }
}

TEST_CASE("encodeLargeText converts UTF-8 to glyph codes") {
    u16 codes[8];
    u32 missing = 0;
    CHECK(encodeLargeText("オプション", codes, 8, &missing) == 5);
    CHECK(codes[0] == 87);
    CHECK(codes[1] == 152);
    CHECK(codes[2] == 94);
    CHECK(codes[3] == 162);
    CHECK(codes[4] == 128);
    CHECK(encodeLargeText("設定", codes, 8, &missing) == 2);
    CHECK(codes[0] == 782);
    CHECK(codes[1] == 907);
    CHECK(encodeLargeText("", codes, 8, &missing) == 0);
}

TEST_CASE("encodeLargeText rejects characters the font lacks") {
    u16 codes[8];
    u32 missing = 0;
    CHECK(encodeLargeText("F", codes, 8, &missing) == 0);
    CHECK(missing == U'F');
    CHECK(encodeLargeText("設定X", codes, 8, &missing) == 0);
    CHECK(missing == U'X');
    CHECK(encodeLargeText("設定", codes, 1, &missing) == 0);
    CHECK(missing == 0);
    CHECK(encodeLargeText("\xFF", codes, 8, &missing) == 0);
}
