#pragma once
/* The large font's glyph table (docs/settings.md). C units include a2c.h first. */

#ifdef __cplusplus
#include "types.h"
#include <string_view>
namespace smt {
/// Codes 1-1451 of the large font (12x12, fontDrawStringLarge).
constexpr u32 largeFontCodeCount = 1451;

/// The character a glyph code draws, or 0 if the code is outside 1-1451.
u32 getLargeFontChar(u16 code);
/// The glyph code that draws codepoint, or 0 if the font has no glyph for it. ASCII is drawn with the ASCII font, not this table.
u16 getLargeFontCode(u32 codepoint);
/// Encodes UTF-8 text as glyph codes. Returns the code count, or 0 if a character is missing or codes is too small; *missing is then that character (0 when only codes was too small).
u32 encodeLargeText(std::string_view text, u16 *codes, u32 capacity, u32 *missing);
}
#else
typedef u32 FontChar;
typedef u16 FontCode;
FontChar smtGetLargeFontChar(FontCode code);
FontCode smtGetLargeFontCode(FontChar codepoint);
u32 smtEncodeLargeText(const char *text, FontCode *codes, u32 capacity, FontChar *missing);
#endif

/* Small font codes (fontDrawStringSmall): A-Z are 0xAF-0xC8 (winYesNoItems), 0x2F (after the kana) is the blank glyph. */
#define FONT_SPACE 0x2F
#define FONT_LETTER(c) (0xAF + ((c) - 'A'))
