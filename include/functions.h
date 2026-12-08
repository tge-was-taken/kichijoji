#pragma once
#include "types.h"
#include <array>
#include <vector>

namespace smt {
/// Dense lookups between PS1 code addresses and host function bodies, built once from smtTable_functions. Each table
/// holds one u32 per possible start, 0 where no function starts.
struct FunctionIndex {
    /// Aborts if host bodies are not a multiple of 16 bytes apart (the host table steps by 16); they are 16-aligned.
    FunctionIndex();
    /// Host body of the function at PS1 address `game`, in the EXE or in overlay `overlay`'s window; 0 if none.
    u32 getHost(u32 game, s32 overlay) const;
    /// PS1 start of the function whose host body is at `host`; 0 if `host` is no function body.
    u32 getGame(u32 host) const;
    /// The integer entry of the function whose host body is at `host`; 0 if there is none.
    u32 getCall(u32 host) const;
    /// The table flags (a2c.h A2C_*) of the function whose host body is at `host`; 0 if there is none.
    u32 getFlags(u32 host) const;
    /// Bytes held by the tables.
    std::size_t getSize() const;

    static constexpr u32 hostStep = 16;
    u32 exeStart = 0, windowStart = 0, hostStart = 0;
    std::vector<u32> exe;                       ///< index (game - exeStart) / 4
    std::array<std::vector<u32>, 8> overlays;   ///< per overlay, index (game - windowStart) / 4
    std::vector<u32> hosts;                     ///< index (host - hostStart) / hostStep: the PS1 start
    std::vector<u32> calls;                     ///< the same index: the function's integer entry
    std::vector<u32> flags;                     ///< the same index: its table flags
};

/// The process's index, built on first use.
const FunctionIndex &getFunctionIndex();
}
