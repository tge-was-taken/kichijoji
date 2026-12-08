#pragma once
#include "config.h"
#include "gpu.h"
#include <SDL3/SDL_rect.h>
#include <utility>
#include <vector>

namespace smt {
struct Screen;
struct PresentTarget;

/// Real CRT Phosphor's parameters (its params.inc), in the order of the Crt cbuffer in src/shaders/crt/crt.hlsli.
struct alignas(16) CrtParameters {
    float softAll;
    float lumaBlur, lumaTail, peaking, chromaBlur, chromaTail, saturation, hue;
    float levelBlack, levelWhite, curveLow, curveHigh, gammaIn, whiteRed, whiteGreen, whiteBlue;
    float verticalBlur, beamDark, beamBright;
    float glow, glowRadius;
    float maskPitch, maskSize, stripeDark, stripeBright, stripeEdge;
    float meltStart, meltEnd, meltDark, meltBright, meltBlob, converge;
    float rgbBlurX, rgbBlurY, knee, finalBlur, bright;
    float maskType, slotHeight, slotGap, slotEdge, slotMelt, slotLock, slotLines, slotShape, slotAdjust, slotDepth;
    float curvature, corner, vignette;
    float intensity;  ///< 0 the plain picture to 1 the full filter (display.crt_intensity)
};

/// The shader's passes that run, in order. Its dither pass (for Mega Drive patterns) and afterglow passes do nothing
/// at the PS1 presets' values and are not ported.
/// postKept: post writing a second target too.
enum class CrtPass : u8 { boxRows, box, soft, kern, signal, verticalBlur, glowH, glowV, beam, rgb, post, postKept, count };

/// The parameters for a picture `pictureHeight` pixels tall: the shader's PS1 preset for 4K monitors from 1620 lines
/// (halfway to 2160), its 1080p (Ally) one below, with the mask and curvature settings.
CrtParameters getCrtParameters(const DisplaySettings &display, u32 pictureHeight);

/// Real CRT Phosphor's passes (src/shaders/crt/crt_*.frag.hlsl): the screen through a TV's signal path, scanlines and
/// phosphor mask, drawn into the picture's rectangle of a target with black around it.
struct CrtFilter {
    explicit CrtFilter(Gpu &gpu);
    ~CrtFilter();
    CrtFilter(const CrtFilter &) = delete;
    CrtFilter &operator=(const CrtFilter &) = delete;
    /// Releases the GPU objects; they are made again when next drawn with.
    void releaseObjects();
    /// Records the passes on `commands`: `crop` of the screen (in its pixels) into `area` of the target; each channel
    /// to the power `gamma` first. `kept`, a texture of the target's size and format, gets the same.
    void draw(SDL_GPUCommandBuffer *commands, const Screen &screen, const PresentTarget &target, const SDL_Rect &area,
        const SDL_Rect &crop, const DisplaySettings &display, float gamma, SDL_GPUTexture *kept = nullptr);

    /// A texture the passes draw into.
    struct Image {
        SDL_GPUTexture *texture = nullptr;
        u32 width = 0, height = 0;
    };
    struct Pipeline {
        CrtPass pass;
        SDL_GPUTextureFormat format;
        SDL_GPUGraphicsPipeline *pipeline;
    };

    Gpu &gpu;
    SDL_GPUSampler *nearest = nullptr;  ///< made when first drawn with, as linear
    SDL_GPUSampler *linear = nullptr;
    /// Made when first drawn with.
    std::vector<Pipeline> pipelines;
    /// The picture in PS1 pixels: 8 bits per channel (box, soft, signal) and float (vertical blur, glow). The box
    /// output stays for the last pass, which mixes it in by the intensity.
    Image native8[3], native16[3];
    /// At a scale above 1: PS1 pixel columns by screen rows, the box pass's row sums.
    Image boxRows;
    Image weights;
    /// The picture's size: beam, mask and horizontal blur.
    Image view[2];
};
}
