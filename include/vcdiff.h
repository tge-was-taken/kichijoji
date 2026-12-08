#pragma once
#include "types.h"
#include <span>
#include <string>
#include <vector>

namespace smt {
/// Applies a VCDIFF delta (RFC 3284) as xdelta3 writes it: default code table, an optional application header,
/// per-window adler32 and LZMA (xz) secondary compression of the sections, one stream per section kind.
/// @return what is wrong with the delta or the result, empty when `target` holds the result
std::string applyVcdiff(std::span<const u8> delta, std::span<const u8> source, std::vector<u8> &target);
u32 getAdler32(std::span<const u8> data);
}
