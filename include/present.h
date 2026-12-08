#pragma once
#include "config.h"
#include "crt.h"
#include "display.h"
#include "gpu.h"
#include <SDL3/SDL_rect.h>
#include <string>
#include <utility>
#include <vector>

namespace smt {
struct Renderer;

/// A texture Present::draw draws into, all of it.
struct PresentTarget {
    SDL_GPUTexture *texture = nullptr;
    SDL_GPUTextureFormat format = SDL_GPU_TEXTUREFORMAT_INVALID;
    u32 width = 0, height = 0;
};

/// The picture's size in PS1 pixels after the overscan crop, of a screen `width` PS1 pixels wide.
SDL_Point getShownSize(OverscanCrop crop, u32 width = screenWidth);
/// A screen's width in PS1 pixels (getScreenWidth), screenWidth without a screen.
u32 getScreenPixelWidth(const Screen &screen);
/// The part of a screen shown by the overscan crop, in the screen texture's pixels.
SDL_Rect getScreenCrop(const Screen &screen, OverscanCrop crop);
/// Where the picture of a screen `screenPixelWidth` PS1 pixels wide goes in a target of width x height: centered, by
/// the aspect, integer scale and overscan crop.
SDL_Rect getPictureRect(u32 width, u32 height, const DisplaySettings &display, u32 screenPixelWidth = screenWidth);

/// Draws screens into the window's size by the display settings: aspect, integer scale, overscan crop, brightness and
/// screen filter. Any thread, one at a time.
struct Present {
    explicit Present(Gpu &gpu);
    ~Present();
    Present(const Present &) = delete;
    Present &operator=(const Present &) = delete;
    /// Records the draw of `screen` into `target` on `commands`: the picture, black around it; all black without a
    /// screen. A notice line shows in a box at the picture's top left. `kept`, a texture of the target's size and
    /// format, gets the same picture.
    void draw(SDL_GPUCommandBuffer *commands, const Screen &screen, const PresentTarget &target,
        const DisplaySettings &display, const std::string &notice = {}, SDL_GPUTexture *kept = nullptr);
    /// Releases the GPU objects; they are made again when next drawn with.
    void releaseObjects();
    void createSampler();
    /// The present pipeline for a target format, made when first used.
    SDL_GPUGraphicsPipeline *getPipeline(SDL_GPUTextureFormat format);
    void drawNotice(SDL_GPUCommandBuffer *commands, const PresentTarget &target, const SDL_Rect &picture,
        const std::string &notice);
    /// Counts one draw of the picture or notice in its own pass.
    void countDraw();
    Gpu &gpu;
    SDL_GPUSampler *sampler = nullptr;  ///< made when first drawn with
    std::vector<std::pair<SDL_GPUTextureFormat, SDL_GPUGraphicsPipeline *>> pipelines;
    CrtFilter crt;
    /// The notice box image of noticeText, in PS1 pixels.
    SDL_GPUTexture *noticeTexture = nullptr;
    std::string noticeText;
    u32 noticeWidth = 0, noticeHeight = 0;
};

/// Records a copy of the top left width x height of `source` into `target`.
void copyImage(GpuCounts &counts, SDL_GPUCommandBuffer *commands, SDL_GPUTexture *source, SDL_GPUTexture *target,
    u32 width, u32 height);

/// Draws the last screen the renderer presented as a window of width x height shows it (0: by display.scale) and
/// writes it to `path` as a PNG; nothing before the first present.
void writeWindow(Renderer &renderer, const DisplaySettings &display, u32 width, u32 height, const std::string &path,
    const std::string &notice = {});
}
