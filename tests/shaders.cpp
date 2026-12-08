// D3D12 links a vertex shader's outputs to the fragment shader's inputs by register, and the shader compiler drops
// unused inputs, so each pair of the pipelines is checked here: every input must be an output at the same place.
#include "types.h"
#include <doctest.h>
#include <algorithm>
#include <cstring>
#include <optional>
#include <span>
#include <string>
#include <vector>

using namespace smt;

namespace {
constexpr u8 drawVertex[] = {
#embed "draw.vert.dxil"
};
constexpr u8 drawPlainVertex[] = {
#embed "draw_plain.vert.dxil"
};
constexpr u8 drawFragment[] = {
#embed "draw.frag.dxil"
};
constexpr u8 drawWalkFragment[] = {
#embed "draw_walk.frag.dxil"
};
constexpr u8 drawFilterFragment[] = {
#embed "draw_filter.frag.dxil"
};
constexpr u8 drawPlainFragment[] = {
#embed "draw_plain.frag.dxil"
};
constexpr u8 displayVertex[] = {
#embed "display.vert.dxil"
};
constexpr u8 displayFragment[] = {
#embed "display.frag.dxil"
};
constexpr u8 resampleVertex[] = {
#embed "resample.vert.dxil"
};
constexpr u8 resampleFragment[] = {
#embed "resample.frag.dxil"
};
constexpr u8 presentFragment[] = {
#embed "present.frag.dxil"
};
constexpr u8 uiVertex[] = {
#embed "ui.vert.dxil"
};
constexpr u8 uiFragment[] = {
#embed "ui.frag.dxil"
};
constexpr u8 crtBoxRows[] = {
#embed "crt_box_rows.frag.dxil"
};
constexpr u8 crtBox[] = {
#embed "crt_box.frag.dxil"
};
constexpr u8 crtSoft[] = {
#embed "crt_soft.frag.dxil"
};
constexpr u8 crtKern[] = {
#embed "crt_kern.frag.dxil"
};
constexpr u8 crtSignal[] = {
#embed "crt_signal.frag.dxil"
};
constexpr u8 crtVblur[] = {
#embed "crt_vblur.frag.dxil"
};
constexpr u8 crtGlowH[] = {
#embed "crt_glow_h.frag.dxil"
};
constexpr u8 crtGlowV[] = {
#embed "crt_glow_v.frag.dxil"
};
constexpr u8 crtBeam[] = {
#embed "crt_beam.frag.dxil"
};
constexpr u8 crtRgb[] = {
#embed "crt_rgb.frag.dxil"
};
constexpr u8 crtPost[] = {
#embed "crt_post.frag.dxil"
};
constexpr u8 crtPostKept[] = {
#embed "crt_post_kept.frag.dxil"
};

struct SignatureElement {
    std::string name;
    u32 index;
    u32 reg;
    u8 mask;
};

struct ShaderPair {
    const char *name;
    std::span<const u8> vertex;
    std::span<const u8> fragment;
};

u32 readU32(std::span<const u8> data, std::size_t offset) {
    REQUIRE(offset + 4 <= data.size());
    u32 value;
    std::memcpy(&value, data.data() + offset, sizeof value);
    return value;
}

// The DXBC container's part with this four character code.
std::optional<std::span<const u8>> findPart(std::span<const u8> container, const char *code) {
    constexpr std::size_t partCountOffset = 28, partOffsets = 32;
    const u32 count = readU32(container, partCountOffset);
    for (u32 i = 0; i < count; ++i) {
        const u32 offset = readU32(container, partOffsets + i * 4);
        const u32 size = readU32(container, offset + 4);
        REQUIRE(offset + 8 + size <= container.size());
        if (std::memcmp(container.data() + offset, code, 4) == 0)
            return container.subspan(offset + 8, size);
    }
    return std::nullopt;
}

// An ISG1 or OSG1 part: a count, an offset, then 32-byte elements whose names are offsets into the part.
std::vector<SignatureElement> readSignature(std::span<const u8> container, const char *code) {
    const std::optional<std::span<const u8>> part = findPart(container, code);
    REQUIRE(part);
    constexpr std::size_t elementSize = 32, nameOffset = 4, indexOffset = 8, registerOffset = 20, maskOffset = 24;
    const u32 count = readU32(*part, 0), first = readU32(*part, 4);
    std::vector<SignatureElement> elements;
    for (u32 i = 0; i < count; ++i) {
        const std::size_t at = first + i * elementSize;
        REQUIRE(at + elementSize <= part->size());
        const u32 name = readU32(*part, at + nameOffset);
        REQUIRE(name < part->size());
        const char *text = reinterpret_cast<const char *>(part->data() + name);
        elements.push_back({std::string(text, strnlen(text, part->size() - name)), readU32(*part, at + indexOffset),
            readU32(*part, at + registerOffset), (*part)[at + maskOffset]});
    }
    return elements;
}
}

TEST_CASE("each fragment shader input is a vertex shader output in the same register") {
    const ShaderPair pairs[] = {
        {"draw", drawVertex, drawFragment},
        {"draw walk", drawVertex, drawWalkFragment},
        {"draw filter", drawPlainVertex, drawFilterFragment},
        {"draw plain", drawPlainVertex, drawPlainFragment},
        {"display", displayVertex, displayFragment},
        {"resample", resampleVertex, resampleFragment},
        {"present", resampleVertex, presentFragment},
        {"ui", uiVertex, uiFragment},
        {"crt box rows", resampleVertex, crtBoxRows},
        {"crt box", resampleVertex, crtBox},
        {"crt soft", resampleVertex, crtSoft},
        {"crt kern", resampleVertex, crtKern},
        {"crt signal", resampleVertex, crtSignal},
        {"crt vblur", resampleVertex, crtVblur},
        {"crt glow h", resampleVertex, crtGlowH},
        {"crt glow v", resampleVertex, crtGlowV},
        {"crt beam", resampleVertex, crtBeam},
        {"crt rgb", resampleVertex, crtRgb},
        {"crt post", resampleVertex, crtPost},
        {"crt post kept", resampleVertex, crtPostKept},
    };
    for (const ShaderPair &pair : pairs) {
        CAPTURE(pair.name);
        const std::vector<SignatureElement> outputs = readSignature(pair.vertex, "OSG1");
        for (const SignatureElement &input : readSignature(pair.fragment, "ISG1")) {
            CAPTURE(input.name);
            CAPTURE(input.index);
            const auto output = std::ranges::find_if(outputs,
                [&](const SignatureElement &e) { return e.name == input.name && e.index == input.index; });
            REQUIRE(output != outputs.end());
            CHECK(output->reg == input.reg);
            CHECK(output->mask == input.mask);
        }
    }
}
