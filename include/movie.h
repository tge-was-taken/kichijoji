#pragma once
#include "types.h"
#include <array>
#include <span>
#include <vector>

namespace smt {
/// A video frame of an STR file: its sectors' payloads joined, as libds's ring hands it to DecDCTvlc.
struct MovieFrame {
    u32 number = 0;      ///< the STR frame number, from 1
    u16 width = 0, height = 0;
    u32 lastSector = 0;  ///< index in the file of its last sector
    std::vector<u8> bitstream;
};

/// An STR file split into its video frames and its XA audio sectors (indices into the file's sectors).
struct MovieStream {
    std::vector<MovieFrame> frames;
    std::vector<u32> audioSectors;
    /// Sectors per second as a fraction: the XA rate times the sectors from one audio sector to the next, over the
    /// stereo frames an audio sector holds. The audio then plays as fast as the stream arrives: 150 in every SMT1 movie.
    u32 rateNumerator = 0, rateDenominator = 1;

    /// @return the sectors the stream has played after `frames` output frames at `sampleRate`
    u32 getStreamPosition(u64 frames, u32 sampleRate) const {
        return static_cast<u32>(frames * rateNumerator / (u64{rateDenominator} * sampleRate));
    }
};

/// Splits a file of modeTwoSectorSize sectors. Video sectors carry the 0x8001 STR header; audio sectors have the
/// submode audio bit and a fixed interleave (aborts otherwise). A frame whose sectors are not all present is dropped.
MovieStream splitMovie(std::span<const u8> sectors);

/// MDEC run-length halfwords of a BS frame (versions 1-3), as libpress's DecDCTvlc writes them after the command
/// word: one DC word and AC words per block, 0xFE00 ending each block, padded with 0xFE00 to the header's length.
std::vector<u16> decodeBitstream(std::span<const u8> frame);

/// Decodes the macroblocks of `rl` in the MDEC's order (columns of 16 pixels, top to bottom) into VRAM words:
/// 24-bit rows of width * 3 / 2 halfwords, or 15-bit pixels with the mask bit set. `pixels` is resized.
void decodeFrame(std::span<const u16> rl, u32 width, u32 height, bool rgb24, std::vector<u16> &pixels);

/// Decodes one macroblock (Cr, Cb, Y0-Y3) into 16x16 RGB bytes. @return the halfwords it read
u32 decodeMacroblock(std::span<const u16> rl, std::span<u8, 16 * 16 * 3> rgb);

/// XA ADPCM of the CD drive: 18 sound groups per sector, 4-bit or 8-bit, mono or stereo.
struct XaDecoder {
    std::array<std::array<s32, 2>, 2> history{};  ///< per channel: the last two samples
    u8 coding = 0xFF;                              ///< the subheader coding byte of the last sector

    /// Decodes a sector (subheader first) into `pcm`: frames of left and right, a mono sample twice.
    void decodeSector(std::span<const u8> sector, std::vector<s16> &pcm);
    /// @return the sample rate of the last decoded sector: 37800 or 18900
    u32 getRate() const { return coding & 4 ? 18900 : 37800; }
};

/// The drive's output stage: 18900 Hz doubled, then 37800 Hz to 44100 Hz by the 7-phase zigzag filter (6 in, 7 out),
/// through the CD attenuation (unity: left to left and right to right at 0x80).
struct XaResampler {
    std::array<std::array<s16, 32>, 2> ring{};
    u32 position = 0;
    s32 step = 6;
    std::array<s16, 2> last{};

    /// Appends the 44100 Hz frames of `pcm` (frames of left and right at `rate`) to `out`.
    void resample(std::span<const s16> pcm, u32 rate, std::vector<s16> &out);
};
}
