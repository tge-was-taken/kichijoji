#pragma once
#include "types.h"
#include <array>
#include <span>
#include <string>

namespace smt {
/// SHA-256 over data given in parts.
struct Sha256 {
    Sha256();
    void update(std::span<const u8> data);
    /// @return the digest; the state is used up
    std::array<u8, 32> finish();

    std::array<u32, 8> state;
    std::array<u8, 64> block{};
    u64 length = 0;
};

/// @return the SHA-256 of `data` as 64 lowercase hex digits
std::string getSha256(std::span<const u8> data);
std::string getHex(std::span<const u8> bytes);
}
