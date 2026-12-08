#pragma once
#include "types.h"

namespace smt {

/// Flags of a GameFunction, as tools/asm2c.cs writes them (include/a2c.h).
enum FunctionFlag : u32 {
    functionTranslated = 1,
    functionReplaced = 2,
    functionMissing = 4,
    functionUsesGte = 8,
    functionReturnsValue = 16,    ///< the IDB prototype returns a value: v0 is the result
    functionExact = 32,           ///< replaced by a native body the replay checks against the vectors
};

/// Native view of the marked `struct A2cFunction`: its pointers are 32 bits wide there.
struct GameFunction {
    u32 game;      ///< PS1 start address
    u32 ida;       ///< IDB start address (overlay functions sit at their own IDB segment)
    s32 overlay;   ///< overlay index 0-7, -1 for the EXE
    u32 flags;     ///< FunctionFlag bits
    u32 host;      ///< host address of the function's body
    u32 call;      ///< host address of its integer entry (include/game.h GameEntry), 0 without a body
    u32 name;      ///< host address of its name
};

/// Native view of the marked `struct A2cBlock`: one block of game data in smt_data.
struct GameBlock {
    u32 game;      ///< PS1 start address
    u32 size;
    s32 overlay;   ///< overlay index 0-7 for an overlay's block in the window, -1 otherwise
    u32 host;      ///< host address of the block
    u32 name;
};

/// A jump table's game range (`struct A2cJumpTable`): its words are PS1 code addresses translated code switches on.
struct GameJumpTable {
    u32 game, size;
    s32 overlay;
};

/// Native view of the marked `struct SmtFixup`: a pointer word at `offset` in a block and the host address it holds.
struct DataFixup {
    u32 offset, value;
};

/// Native view of the marked `struct SmtFill` (tools/data.cs WriteFill): a block the startup fill copies from a disc file.
struct DataFill {
    u32 file;        ///< host address of the file's name
    u32 fileOffset;  ///< where the block's bytes start in the file
    u32 image;       ///< host address the bytes and fixups go to
    u32 block;       ///< the live block that gets a copy of the image, 0 when the image is the block
    u32 size;
    u32 fixups;      ///< host address of fixupCount DataFixup
    u32 fixupCount;
    u32 english;     ///< 1: only the English disc has the file
};

/// Native view of the marked `struct SmtEnglishFixup`: a pointer word the English disc changes.
struct EnglishFixup {
    u32 image, offset, value;
};

/// A game function as native code and the replay call it: its IDB prototype applied to argument words (a0-a3, then the
/// stack words from sp + 16), v0 out.
using GameEntry = u32 (*)(const u32 *words);

inline const char *getName(u32 host) { return reinterpret_cast<const char *>(static_cast<std::uintptr_t>(host)); }

}

extern "C" {
extern const smt::GameFunction smtTable_functions[];
extern const smt::u32 smtTable_functionCount;
extern const smt::GameBlock smtTable_blocks[];
extern const smt::u32 smtTable_blockCount;
extern const smt::u32 smtTable_overlayIds[8];
extern const smt::GameJumpTable smtTable_jumpTables[];
extern const smt::u32 smtTable_jumpTableCount;
extern const smt::DataFill smtTable_fills[];
extern const smt::u32 smtTable_fillCount;
extern const smt::EnglishFixup smtTable_englishFixups[];
extern const smt::u32 smtTable_englishFixupCount;
}
