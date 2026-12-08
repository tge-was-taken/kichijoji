// The window's picture: a screen drawn into the window's size by the display settings.
#include "present.h"
#include "log.h"
#include "renderer.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstring>

namespace smt {
namespace {
constexpr u8 vertexSpirv[] = {
#embed "resample.vert.spv"
};
constexpr u8 vertexDxil[] = {
#embed "resample.vert.dxil"
};
constexpr u8 fragmentSpirv[] = {
#embed "present.frag.spv"
};
constexpr u8 fragmentDxil[] = {
#embed "present.frag.dxil"
};
constexpr SDL_GPUTextureFormat windowImageFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
constexpr u32 neutralBrightness = 100;
// The notice box: white 8x8 text on dark grey, padded, this many PS1 pixels from the picture's top left.
constexpr s32 noticeMargin = 8, noticePadding = 3;
constexpr SDL_Color noticeBackground = {24, 24, 32, 255}, noticeForeground = {255, 255, 255, 255};
constexpr u32 rgbaBytes = 4;

// Fragment uniforms (present.frag.hlsl Present).
struct PresentUniforms {
    s32 area[4];
    s32 crop[4];
    s32 size[2];
    u32 filter;  // ScreenFilter
    float gamma;
};

// The brightness as an exponent of each channel: above 100% lifts the middle shades.
float getGamma(const DisplaySettings &display) {
    return static_cast<float>(neutralBrightness) / static_cast<float>(std::max(display.brightness, 1u));
}
}

SDL_Point getShownSize(OverscanCrop crop, u32 width) {
    // The safe area keeps the same part of a wide screen's width, so the picture keeps its aspect; even, so both edges
    // lose the same.
    if (crop == OverscanCrop::safeArea)
        return {static_cast<s32>(width * safeAreaWidth / screenWidth & ~1u), static_cast<s32>(safeAreaHeight)};
    return {static_cast<s32>(width), static_cast<s32>(screenHeight)};
}

u32 getScreenPixelWidth(const Screen &screen) {
    const u32 scale = screen.height / screenHeight;
    return scale ? screen.width / scale : screenWidth;
}

SDL_Rect getScreenCrop(const Screen &screen, OverscanCrop crop) {
    const s32 scale = static_cast<s32>(screen.height / screenHeight);
    const u32 width = getScreenPixelWidth(screen);
    const SDL_Point shown = getShownSize(crop, width);
    const s32 left = (static_cast<s32>(width) - shown.x) / 2, top = (static_cast<s32>(screenHeight) - shown.y) / 2;
    return {left * scale, top * scale, shown.x * scale, shown.y * scale};
}

SDL_Rect getPictureRect(u32 width, u32 height, const DisplaySettings &display, u32 screenPixelWidth) {
    const SDL_Point shown = getShownSize(display.overscanCrop, screenPixelWidth);
    const u32 shownWidth = static_cast<u32>(shown.x), shownHeight = static_cast<u32>(shown.y);
    u32 scaledWidth = width, scaledHeight = height;
    if (display.aspect == Aspect::original) {
        scaledWidth = std::min(width, height * shownWidth / shownHeight);
        scaledHeight = std::min(height, width * shownHeight / shownWidth);
    }
    if (display.integerScale) {
        const u32 factorX = std::max(1u, scaledWidth / shownWidth), factorY = std::max(1u, scaledHeight / shownHeight);
        const u32 factor = std::min(factorX, factorY);
        const bool keepAspect = display.aspect == Aspect::original;
        scaledWidth = std::min(width, shownWidth * (keepAspect ? factor : factorX));
        scaledHeight = std::min(height, shownHeight * (keepAspect ? factor : factorY));
    }
    return {static_cast<s32>((width - scaledWidth) / 2), static_cast<s32>((height - scaledHeight) / 2),
        static_cast<s32>(scaledWidth), static_cast<s32>(scaledHeight)};
}

Present::Present(Gpu &gpu) : gpu(gpu), crt(gpu) {}

void Present::countDraw() {
    gpu.counts.addDraw(GpuUse::present);
    GpuCounts::add(gpu.counts.renderPasses);
    GpuCounts::add(gpu.counts.pipelineBinds);
    GpuCounts::add(gpu.counts.textureBinds);
}

Present::~Present() { releaseObjects(); }

void Present::releaseObjects() {
    for (const auto &[format, pipeline] : pipelines)
        SDL_ReleaseGPUGraphicsPipeline(gpu.device, pipeline);
    pipelines.clear();
    if (sampler)
        SDL_ReleaseGPUSampler(gpu.device, sampler);
    sampler = nullptr;
    if (noticeTexture)
        SDL_ReleaseGPUTexture(gpu.device, noticeTexture);
    noticeTexture = nullptr;
    crt.releaseObjects();
}

void Present::createSampler() {
    SDL_GPUSamplerCreateInfo info{};
    // The shader reads with Load; the binding still takes a sampler.
    info.min_filter = SDL_GPU_FILTER_NEAREST;
    info.mag_filter = SDL_GPU_FILTER_NEAREST;
    info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    info.address_mode_u = info.address_mode_v = info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    sampler = SDL_CreateGPUSampler(gpu.device, &info);
    if (!sampler)
        failGpu("SDL_CreateGPUSampler");
}

SDL_GPUGraphicsPipeline *Present::getPipeline(SDL_GPUTextureFormat format) {
    const auto found = std::ranges::find(pipelines, format, &decltype(pipelines)::value_type::first);
    if (found != pipelines.end())
        return found->second;
    SDL_GPUShader *vertex = createShader(gpu.device, {vertexSpirv, vertexDxil}, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    SDL_GPUShader *fragment = createShader(gpu.device, {fragmentSpirv, fragmentDxil}, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    pipelines.emplace_back(format, createScreenPipeline(gpu.device, vertex, fragment, format));
    SDL_ReleaseGPUShader(gpu.device, vertex);
    SDL_ReleaseGPUShader(gpu.device, fragment);
    return pipelines.back().second;
}

namespace {
// The notice box as RGBA8 pixels, drawn with SDL's debug font.
SDL_Surface *drawNoticeImage(const std::string &text) {
    const s32 width = static_cast<s32>(text.size()) * SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE + 2 * noticePadding;
    const s32 height = SDL_DEBUG_TEXT_FONT_CHARACTER_SIZE + 2 * noticePadding;
    SDL_Surface *surface = SDL_CreateSurface(width, height, SDL_PIXELFORMAT_RGBA32);
    if (!surface)
        failSdl("SDL_CreateSurface");
    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
    if (!renderer)
        failSdl("SDL_CreateSoftwareRenderer");
    SDL_SetRenderDrawColor(renderer, noticeBackground.r, noticeBackground.g, noticeBackground.b, noticeBackground.a);
    SDL_RenderClear(renderer);
    SDL_SetRenderDrawColor(renderer, noticeForeground.r, noticeForeground.g, noticeForeground.b, noticeForeground.a);
    if (!SDL_RenderDebugText(renderer, noticePadding, noticePadding, text.c_str()) || !SDL_FlushRenderer(renderer))
        failSdl("SDL_RenderDebugText");
    SDL_DestroyRenderer(renderer);
    return surface;
}
}

void copyImage(GpuCounts &counts, SDL_GPUCommandBuffer *commands, SDL_GPUTexture *source, SDL_GPUTexture *target,
    u32 width, u32 height) {
    GpuCounts::add(counts.copies);
    SDL_GPUBlitInfo blit{};
    blit.source.texture = source;
    blit.source.w = width;
    blit.source.h = height;
    blit.destination.texture = target;
    blit.destination.w = width;
    blit.destination.h = height;
    blit.load_op = SDL_GPU_LOADOP_DONT_CARE;
    blit.filter = SDL_GPU_FILTER_NEAREST;
    SDL_BlitGPUTexture(commands, &blit);
}

void Present::drawNotice(SDL_GPUCommandBuffer *commands, const PresentTarget &target, const SDL_Rect &picture,
    const std::string &notice) {
    if (notice != noticeText || !noticeTexture) {
        SDL_Surface *image = drawNoticeImage(notice);
        if (noticeTexture)
            SDL_ReleaseGPUTexture(gpu.device, noticeTexture);
        noticeWidth = static_cast<u32>(image->w);
        noticeHeight = static_cast<u32>(image->h);
        noticeTexture = createTexture(gpu.device, SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, noticeWidth, noticeHeight);
        const u32 rowBytes = noticeWidth * rgbaBytes;
        SDL_GPUTransferBuffer *upload =
            createTransferBuffer(gpu.device, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, rowBytes * noticeHeight);
        u8 *mapped = static_cast<u8 *>(SDL_MapGPUTransferBuffer(gpu.device, upload, false));
        if (!mapped)
            failGpu("SDL_MapGPUTransferBuffer");
        for (u32 y = 0; y < noticeHeight; y++)
            std::memcpy(mapped + y * rowBytes, static_cast<const u8 *>(image->pixels) + y * image->pitch, rowBytes);
        SDL_UnmapGPUTransferBuffer(gpu.device, upload);
        SDL_DestroySurface(image);
        SDL_GPUCopyPass *copy = SDL_BeginGPUCopyPass(commands);
        const SDL_GPUTextureTransferInfo source{upload, 0, noticeWidth, noticeHeight};
        SDL_GPUTextureRegion destination{};
        destination.texture = noticeTexture;
        destination.w = noticeWidth;
        destination.h = noticeHeight;
        destination.d = 1;
        SDL_UploadToGPUTexture(copy, &source, &destination, false);
        GpuCounts::add(gpu.counts.uploads);
        GpuCounts::add(gpu.counts.uploadBytes, rowBytes * noticeHeight);
        SDL_EndGPUCopyPass(copy);
        SDL_ReleaseGPUTransferBuffer(gpu.device, upload);
        noticeText = notice;
    }
    const s32 scale = std::max(1, picture.h / static_cast<s32>(screenHeight));
    const SDL_Rect box = {picture.x + noticeMargin * scale, picture.y + noticeMargin * scale,
        static_cast<s32>(noticeWidth) * scale, static_cast<s32>(noticeHeight) * scale};
    SDL_Rect shown;
    if (!SDL_GetRectIntersection(&box, &picture, &shown))
        return;
    SDL_GPUColorTargetInfo color{};
    color.texture = target.texture;
    color.load_op = SDL_GPU_LOADOP_LOAD;
    color.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &color, 1, nullptr);
    if (!pass)
        failGpu("SDL_BeginGPURenderPass");
    SDL_BindGPUGraphicsPipeline(pass, getPipeline(target.format));
    SDL_SetGPUScissor(pass, &shown);
    const SDL_GPUTextureSamplerBinding binding{noticeTexture, sampler};
    SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
    const PresentUniforms uniforms{{box.x, box.y, box.w, box.h},
        {0, 0, static_cast<s32>(noticeWidth), static_cast<s32>(noticeHeight)},
        {static_cast<s32>(noticeWidth), static_cast<s32>(noticeHeight)}, static_cast<u32>(ScreenFilter::nearest), 1.0f};
    SDL_PushGPUFragmentUniformData(commands, 0, &uniforms, sizeof uniforms);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    countDraw();
}

void Present::draw(SDL_GPUCommandBuffer *commands, const Screen &screen, const PresentTarget &target,
    const DisplaySettings &display, const std::string &notice, SDL_GPUTexture *kept) {
    if (!sampler)
        createSampler();
    const SDL_Rect picture = getPictureRect(target.width, target.height, display, getScreenPixelWidth(screen));
    const bool crtPicture = screen.texture && display.screenFilter == ScreenFilter::crt && picture.w > 0 && picture.h > 0;
    // The CRT's last pass writes both; other pictures are drawn into the kept texture and copied.
    if (kept && (!crtPicture || !notice.empty())) {
        draw(commands, screen, {kept, target.format, target.width, target.height}, display, notice);
        copyImage(gpu.counts, commands, kept, target.texture, target.width, target.height);
        return;
    }
    if (!notice.empty() && picture.w > 0 && picture.h > 0) {
        draw(commands, screen, target, display);
        drawNotice(commands, target, picture, notice);
        return;
    }
    if (crtPicture) {
        crt.draw(commands, screen, target, picture, getScreenCrop(screen, display.overscanCrop), display,
            getGamma(display), kept);
        return;
    }
    SDL_GPUColorTargetInfo color{};
    color.texture = target.texture;
    color.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
    color.load_op = screen.texture ? SDL_GPU_LOADOP_DONT_CARE : SDL_GPU_LOADOP_CLEAR;
    color.store_op = SDL_GPU_STOREOP_STORE;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, &color, 1, nullptr);
    if (!pass)
        failGpu("SDL_BeginGPURenderPass");
    if (screen.texture) {
        SDL_BindGPUGraphicsPipeline(pass, getPipeline(target.format));
        const SDL_GPUTextureSamplerBinding binding{screen.texture, sampler};
        SDL_BindGPUFragmentSamplers(pass, 0, &binding, 1);
        const SDL_Rect crop = getScreenCrop(screen, display.overscanCrop);
        const PresentUniforms uniforms{{picture.x, picture.y, picture.w, picture.h}, {crop.x, crop.y, crop.w, crop.h},
            {static_cast<s32>(screen.width), static_cast<s32>(screen.height)}, static_cast<u32>(display.screenFilter),
            getGamma(display)};
        SDL_PushGPUFragmentUniformData(commands, 0, &uniforms, sizeof uniforms);
        SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
        countDraw();
    } else
        GpuCounts::add(gpu.counts.renderPasses);
    SDL_EndGPURenderPass(pass);
}

void writeWindow(Renderer &renderer, const DisplaySettings &display, u32 width, u32 height, const std::string &path,
    const std::string &notice) {
    renderer.waitForSubmitThread();
    Gpu &gpu = renderer.gpu;
    std::shared_lock device(gpu.deviceMutex);
    const Screen screen = renderer.shown;
    if (!screen.texture)
        return;
    if (width == 0 || height == 0) {
        const SDL_Point shown = getShownSize(display.overscanCrop);
        const u32 scale = display.scale == autoScale ? fixedScale : display.scale;
        width = static_cast<u32>(shown.x) * scale;
        height = static_cast<u32>(shown.y) * scale;
    }
    std::vector<u32> pixels;
    SDL_GPUTexture *texture = nullptr;
    try {
        texture = createTexture(gpu.device, windowImageFormat, width, height);
        Present present(gpu);
        std::lock_guard hold(gpu.commandMutex);
        SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(gpu.device);
        if (!commands)
            failGpu("SDL_AcquireGPUCommandBuffer");
        present.draw(commands, screen, {texture, windowImageFormat, width, height}, display, notice);
        if (!SDL_SubmitGPUCommandBuffer(commands))
            failGpu("SDL_SubmitGPUCommandBuffer");
        pixels = readTexture(gpu.device, texture, width, height);
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
    }
    if (texture)
        SDL_ReleaseGPUTexture(gpu.device, texture);
    if (!pixels.empty())
        writePng(path, pixels, width, height);
}
}
