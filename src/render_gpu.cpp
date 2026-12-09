// The SDL GPU half of the renderer: the VRAM target and its sample copy, the draw and display pipelines, and the
// submit that runs a frame's command list.
#include "log.h"
#include "redraw.h"
#include "renderer.h"
#include "stall.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <cstring>

namespace smt {
namespace {
constexpr u8 drawVertexSpirv[] = {
#embed "draw.vert.spv"
};
constexpr u8 drawVertexDxil[] = {
#embed "draw.vert.dxil"
};
constexpr u8 drawPlainVertexSpirv[] = {
#embed "draw_plain.vert.spv"
};
constexpr u8 drawPlainVertexDxil[] = {
#embed "draw_plain.vert.dxil"
};
constexpr u8 drawFragmentSpirv[] = {
#embed "draw.frag.spv"
};
constexpr u8 drawFragmentDxil[] = {
#embed "draw.frag.dxil"
};
constexpr u8 drawWalkFragmentSpirv[] = {
#embed "draw_walk.frag.spv"
};
constexpr u8 drawWalkFragmentDxil[] = {
#embed "draw_walk.frag.dxil"
};
constexpr u8 drawFilterFragmentSpirv[] = {
#embed "draw_filter.frag.spv"
};
constexpr u8 drawFilterFragmentDxil[] = {
#embed "draw_filter.frag.dxil"
};
constexpr u8 drawPlainFragmentSpirv[] = {
#embed "draw_plain.frag.spv"
};
constexpr u8 drawPlainFragmentDxil[] = {
#embed "draw_plain.frag.dxil"
};
constexpr u8 displayVertexSpirv[] = {
#embed "display.vert.spv"
};
constexpr u8 displayVertexDxil[] = {
#embed "display.vert.dxil"
};
constexpr u8 displayFragmentSpirv[] = {
#embed "display.frag.spv"
};
constexpr u8 displayFragmentDxil[] = {
#embed "display.frag.dxil"
};
constexpr u8 resampleVertexSpirv[] = {
#embed "resample.vert.spv"
};
constexpr u8 resampleVertexDxil[] = {
#embed "resample.vert.dxil"
};
constexpr u8 resampleFragmentSpirv[] = {
#embed "resample.frag.spv"
};
constexpr u8 resampleFragmentDxil[] = {
#embed "resample.frag.dxil"
};
// VRAM as 15-bit words, the PS1's exact values; true color keeps 8 bits per channel.
constexpr SDL_GPUTextureFormat wordFormat = SDL_GPU_TEXTUREFORMAT_B5G5R5A1_UNORM;
constexpr SDL_GPUTextureFormat trueColorFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
constexpr SDL_GPUTextureFormat screenFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
constexpr u32 vramBytes = vramPixels * sizeof(u16);
// The blend constant of mode 0, B's factor in (B + F) / 2 (draw.frag.hlsl has F's). The device keeps the constant at
// low precision: on dzn only values near 0.5 - 1/64 round every 5-bit (B + F) / 2 down (test "the average rounds").
constexpr float averageFactor = 0.5f - 1.0f / 64.0f;
constexpr SDL_FColor averageColor{averageFactor, averageFactor, averageFactor, 0.0f};
constexpr SDL_FColor trueColorAverage{0.5f, 0.5f, 0.5f, 0.0f};
// Black with the mask bit clear, which VRAM's alpha holds inverted (vram.hlsli getColor).
constexpr SDL_FColor vramClear{0.0f, 0.0f, 0.0f, 1.0f};

// Vertex uniforms of a draw (draw.vert.hlsl Target).
struct TargetUniforms {
    u32 scale = 1;
    u32 pad = 0;
    s32 originX = 0, originY = 0;  ///< the target's top left in VRAM pixels
    u32 width = vramWidth, height = vramHeight;  ///< the target's size in VRAM pixels
    u32 pad2[2] = {};
};
// Fragment uniforms of a draw (draw.frag.hlsl Batch).
enum class Texels : u32 { all, opaque, blended, mixed };
struct DrawUniforms {
    Texels texels = Texels::all;
    u32 scale = 1;
    u32 trueColor = 0;
    u32 scaledTexels = 0;
    s32 originX = 0, originY = 0;
    u32 pad2[2] = {};
};
// Fragment uniforms of the display (display.frag.hlsl Display).
struct DisplayUniforms {
    s32 x, y, w, h;
    u32 rgb24;
    u32 scale;
    u32 trueColor;
    u32 pad;
};
// Fragment uniforms of a copy between scales (resample.frag.hlsl Resample).
struct ResampleUniforms {
    u32 sourceScale;
    u32 targetScale;
    u32 quantize;
    u32 pad;
};

// Copies VRAM words to or from the GPU, which holds the mask bit inverted (vram.hlsli getColor).
void copyFlippingMask(u16 *to, std::span<const u16> words) {
    constexpr u16 maskBit = 1 << 15;
    for (u16 word : words)
        *to++ = word ^ maskBit;
}

SDL_GPUColorTargetBlendState getBlendState(Blend blend) {
    SDL_GPUColorTargetBlendState state{};
    state.enable_blend = blend != Blend::opaque;
    state.src_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    state.dst_color_blendfactor = blend == Blend::average ? SDL_GPU_BLENDFACTOR_CONSTANT_COLOR : SDL_GPU_BLENDFACTOR_ONE;
    state.color_blend_op = blend == Blend::subtract ? SDL_GPU_BLENDOP_REVERSE_SUBTRACT : SDL_GPU_BLENDOP_ADD;
    // Alpha is the mask bit the shader computes.
    state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ONE;
    state.dst_alpha_blendfactor = SDL_GPU_BLENDFACTOR_ZERO;
    state.alpha_blend_op = SDL_GPU_BLENDOP_ADD;
    return state;
}

// Texels::mixed: B's factor is 1 - alpha, 0 for texels without the STP bit. Alpha is stored squared: 1 for those
// (mask bit clear, so draws that set it keep two passes) and under a half for STP texels (mask bit set).
SDL_GPUColorTargetBlendState getMixedBlendState() {
    SDL_GPUColorTargetBlendState state = getBlendState(Blend::add);
    state.dst_color_blendfactor = SDL_GPU_BLENDFACTOR_ONE_MINUS_SRC_ALPHA;
    state.src_alpha_blendfactor = SDL_GPU_BLENDFACTOR_SRC_ALPHA;
    return state;
}

SDL_GPUGraphicsPipeline *createDrawPipeline(SDL_GPUDevice *device, SDL_GPUShader *vertex, SDL_GPUShader *fragment,
    SDL_GPUTextureFormat format, const SDL_GPUColorTargetBlendState &blend) {
    SDL_GPUColorTargetDescription color{};
    color.format = format;
    color.blend_state = blend;
    SDL_GPUVertexBufferDescription buffer{};
    buffer.pitch = sizeof(DrawVertex);
    buffer.input_rate = SDL_GPU_VERTEXINPUTRATE_VERTEX;
    const SDL_GPUVertexAttribute attributes[] = {
        {0, 0, SDL_GPU_VERTEXELEMENTFORMAT_SHORT2, offsetof(DrawVertex, x)},
        {1, 0, SDL_GPU_VERTEXELEMENTFORMAT_SHORT2, offsetof(DrawVertex, u)},
        {2, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4, offsetof(DrawVertex, r)},
        {3, 0, SDL_GPU_VERTEXELEMENTFORMAT_USHORT2, offsetof(DrawVertex, clut)},
        {4, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT, offsetof(DrawVertex, window)},
        {5, 0, SDL_GPU_VERTEXELEMENTFORMAT_SHORT4, offsetof(DrawVertex, edgeX)},
        {6, 0, SDL_GPU_VERTEXELEMENTFORMAT_SHORT4, offsetof(DrawVertex, edgeY)},
        {7, 0, SDL_GPU_VERTEXELEMENTFORMAT_UINT3, offsetof(DrawVertex, edgeColor)},
        {8, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4, offsetof(DrawVertex, edgeV)},
        {9, 0, SDL_GPU_VERTEXELEMENTFORMAT_INT4, offsetof(DrawVertex, rowStep)},
        {10, 0, SDL_GPU_VERTEXELEMENTFORMAT_INT, offsetof(DrawVertex, rowStep) + 4 * sizeof(s32)},
        {11, 0, SDL_GPU_VERTEXELEMENTFORMAT_SHORT2, offsetof(DrawVertex, subX)},
        {12, 0, SDL_GPU_VERTEXELEMENTFORMAT_UBYTE4, offsetof(DrawVertex, uvLimits)},
        {13, 0, SDL_GPU_VERTEXELEMENTFORMAT_SHORT2, offsetof(DrawVertex, subU)},
        {14, 0, SDL_GPU_VERTEXELEMENTFORMAT_SHORT4, offsetof(DrawVertex, area)},
    };
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = vertex;
    info.fragment_shader = fragment;
    info.vertex_input_state.vertex_buffer_descriptions = &buffer;
    info.vertex_input_state.num_vertex_buffers = 1;
    info.vertex_input_state.vertex_attributes = attributes;
    info.vertex_input_state.num_vertex_attributes = std::size(attributes);
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    info.target_info.color_target_descriptions = &color;
    info.target_info.num_color_targets = 1;
    SDL_GPUGraphicsPipeline *pipeline = SDL_CreateGPUGraphicsPipeline(device, &info);
    if (!pipeline)
        failGpu("SDL_CreateGPUGraphicsPipeline");
    return pipeline;
}

SDL_GPUTextureRegion getRegion(SDL_GPUTexture *texture, const VramRect &rect) {
    SDL_GPUTextureRegion region{};
    region.texture = texture;
    region.x = static_cast<u32>(rect.x);
    region.y = static_cast<u32>(rect.y);
    region.w = static_cast<u32>(rect.w);
    region.h = static_cast<u32>(rect.h);
    region.d = 1;
    return region;
}

VramRect scaleRect(const VramRect &rect, u32 scale) {
    const s32 n = static_cast<s32>(scale);
    return {rect.x * n, rect.y * n, rect.w * n, rect.h * n};
}

void setScissor(SDL_GPURenderPass *pass, const VramRect &rect) {
    const SDL_Rect scissor{rect.x, rect.y, rect.w, rect.h};
    SDL_SetGPUScissor(pass, &scissor);
}

void copyRect(SDL_GPUCopyPass *pass, SDL_GPUTexture *from, const VramRect &source, SDL_GPUTexture *to, s32 x, s32 y) {
    SDL_GPUTextureLocation sourceLocation{};
    sourceLocation.texture = from;
    sourceLocation.x = static_cast<u32>(source.x);
    sourceLocation.y = static_cast<u32>(source.y);
    SDL_GPUTextureLocation destination{};
    destination.texture = to;
    destination.x = static_cast<u32>(x);
    destination.y = static_cast<u32>(y);
    SDL_CopyGPUTextureToTexture(pass, &sourceLocation, &destination, static_cast<u32>(source.w),
        static_cast<u32>(source.h), 1, false);
}

// Uniform data pushed last, so a draw with the same values does not push them again.
struct PushedUniforms {
    std::array<u8, 32> bytes{};
    u32 size = 0;

    bool update(const void *data, u32 count) {
        if (count == size && std::memcmp(bytes.data(), data, count) == 0)
            return false;
        std::memcpy(bytes.data(), data, count);
        size = count;
        return true;
    }
};

// The passes of one submit: at most one copy or render pass is open at a time.
struct Passes {
    explicit Passes(GpuCounts &counts) : counts(counts) {}
    GpuCounts &counts;
    SDL_GPUCommandBuffer *commands = nullptr;
    SDL_GPUCopyPass *copy = nullptr;
    SDL_GPURenderPass *render = nullptr;
    SDL_GPUTexture *target = nullptr;  ///< of the open render pass
    // What the open render pass has bound, so a draw binds only what changed.
    struct Bound {
        SDL_GPUGraphicsPipeline *pipeline = nullptr;
        std::array<SDL_GPUTexture *, 2> textures{};
        SDL_GPUBuffer *vertexBuffer = nullptr;
        VramRect scissor{-1, -1, -1, -1};
        bool blendConstants = false;
        PushedUniforms vertexUniforms, fragmentUniforms;
    } bound;

    void end() {
        if (copy)
            SDL_EndGPUCopyPass(copy);
        if (render)
            SDL_EndGPURenderPass(render);
        copy = nullptr;
        render = nullptr;
        target = nullptr;
        bound = {};
    }
    SDL_GPUCopyPass *getCopy() {
        if (!copy) {
            end();
            copy = SDL_BeginGPUCopyPass(commands);
        }
        return copy;
    }
    void copyTexture(SDL_GPUTexture *from, const VramRect &source, SDL_GPUTexture *to, s32 x, s32 y) {
        copyRect(getCopy(), from, source, to, x, y);
        GpuCounts::add(counts.copies);
    }
    void bindPipeline(SDL_GPUGraphicsPipeline *pipeline) {
        if (bound.pipeline == pipeline)
            return;
        SDL_BindGPUGraphicsPipeline(render, pipeline);
        bound.pipeline = pipeline;
        GpuCounts::add(counts.pipelineBinds);
    }
    // All bindings use the one sampler.
    void bindTextures(const SDL_GPUTextureSamplerBinding *textures, u32 count) {
        bool same = true;
        for (u32 i = 0; i < count; ++i) {
            same = same && bound.textures[i] == textures[i].texture;
            bound.textures[i] = textures[i].texture;
        }
        if (same)
            return;
        SDL_BindGPUFragmentSamplers(render, 0, textures, count);
        GpuCounts::add(counts.textureBinds, count);
    }
    void bindVertexBuffer(SDL_GPUBuffer *buffer) {
        if (bound.vertexBuffer == buffer)
            return;
        const SDL_GPUBufferBinding binding{buffer, 0};
        SDL_BindGPUVertexBuffers(render, 0, &binding, 1);
        bound.vertexBuffer = buffer;
    }
    void setScissor(const VramRect &rect) {
        if (bound.scissor == rect)
            return;
        smt::setScissor(render, rect);
        bound.scissor = rect;
    }
    void setBlendConstants(SDL_FColor color) {
        if (bound.blendConstants)
            return;
        SDL_SetGPUBlendConstants(render, color);
        bound.blendConstants = true;
    }
    void pushVertexUniforms(const void *data, u32 size) {
        if (bound.vertexUniforms.update(data, size))
            SDL_PushGPUVertexUniformData(commands, 0, data, size);
    }
    void pushFragmentUniforms(const void *data, u32 size) {
        if (bound.fragmentUniforms.update(data, size))
            SDL_PushGPUFragmentUniformData(commands, 0, data, size);
    }
    void draw(GpuUse use, u32 vertexCount, u32 first) {
        SDL_DrawGPUPrimitives(render, vertexCount, 1, first, 0);
        counts.addDraw(use);
    }
    SDL_GPURenderPass *getRender(SDL_GPUTexture *texture, SDL_GPULoadOp load, SDL_FColor clear = {}) {
        if (render && target == texture)
            return render;
        end();
        SDL_GPUColorTargetInfo color{};
        color.texture = texture;
        color.load_op = load;
        color.store_op = SDL_GPU_STOREOP_STORE;
        color.clear_color = clear;
        render = SDL_BeginGPURenderPass(commands, &color, 1, nullptr);
        if (!render)
            failGpu("SDL_BeginGPURenderPass");
        GpuCounts::add(counts.renderPasses);
        target = texture;
        return render;
    }
};

// The draws of one submit into VRAM, redraw targets and screens, with the objects of the renderer that records them.
struct Draws {
    Passes &passes;
    SDL_GPUBuffer *vertexBuffer;
    SDL_GPUTexture *sampleTexture;
    SDL_GPUTexture *texelTexture;  ///< the sample copy at 1x (the sample copy itself at 1x)
    SDL_GPUSampler *sampler;
    const std::array<DrawPipelines, drawParts::count> &drawPipelines;
    SDL_GPUGraphicsPipeline *displayPipeline;
    u32 scale;
    bool trueColor;
    SDL_GPUTexture *wideCopyTexture;

    // Draws vertices [first, first + count) into `target`, whose top left is VRAM pixel `originX`, `originY`.
    void draw(GpuUse use, SDL_GPUTexture *target, const TargetUniforms &targetUniforms, u32 first, u32 count,
        const DrawKey &key, DrawParts parts, const VramRect &scissor) {
        const DrawPipelines &pipelines = drawPipelines[parts];
        passes.getRender(target, SDL_GPU_LOADOP_LOAD);
        passes.setBlendConstants(trueColor ? trueColorAverage : averageColor);
        passes.setScissor(scaleRect(scissor, scale));
        passes.bindVertexBuffer(vertexBuffer);
        // A wide copy's texels are read at the target's scale from both bindings.
        SDL_GPUTexture *texels = key.wideCopy ? wideCopyTexture : sampleTexture;
        const SDL_GPUTextureSamplerBinding textures[] = {{texels, sampler}, {key.wideCopy ? texels : texelTexture, sampler}};
        passes.bindTextures(textures, 2);
        passes.pushVertexUniforms(&targetUniforms, sizeof targetUniforms);
        DrawUniforms uniforms;
        uniforms.scale = scale;
        uniforms.trueColor = trueColor;
        uniforms.scaledTexels = key.wideCopy;
        uniforms.originX = targetUniforms.originX;
        uniforms.originY = targetUniforms.originY;
        // A primitive whose STP texels blend draws its other texels unblended first, or both in one pass when the
        // mixed pipeline can blend it.
        if (key.texelBlend && !isTwoPass(key)) {
            uniforms.texels = Texels::mixed;
            passes.bindPipeline(pipelines[drawPipeline::mixed]);
            passes.pushFragmentUniforms(&uniforms, sizeof uniforms);
            passes.draw(use, count, first);
            return;
        }
        if (key.texelBlend) {
            uniforms.texels = Texels::opaque;
            passes.bindPipeline(pipelines[static_cast<u32>(Blend::opaque)]);
            passes.pushFragmentUniforms(&uniforms, sizeof uniforms);
            passes.draw(use, count, first);
            uniforms.texels = Texels::blended;
        }
        passes.bindPipeline(pipelines[static_cast<u32>(key.blend)]);
        passes.pushFragmentUniforms(&uniforms, sizeof uniforms);
        passes.draw(use, count, first);
    }
    // The job's spans up to renderer entry `last`, only in `clip` (target pixels at 1x) when given.
    void drawJob(RedrawJob &job, u32 last, const VramRect *clip = nullptr) {
        const TargetUniforms target{scale, 0, job.originX, job.originY, job.width, screenHeight};
        VramRect bounds{0, 0, static_cast<s32>(job.width), static_cast<s32>(screenHeight)};
        if (clip) {
            const s32 left = std::max(clip->x, 0), top = std::max(clip->y, 0);
            bounds = {left, top, std::min(clip->x + clip->w, bounds.w) - left, std::min(clip->y + clip->h, bounds.h) - top};
        }
        for (; job.next < job.spans.size() && job.spans[job.next].entry <= last; ++job.next) {
            const RedrawSpan &span = job.spans[job.next];
            const VramRect &area = span.key.area;
            const s32 left = std::max(area.x, bounds.x), top = std::max(area.y, bounds.y);
            const s32 right = std::min(area.x + area.w, bounds.x + bounds.w);
            const s32 bottom = std::min(area.y + area.h, bounds.y + bounds.h);
            if (right > left && bottom > top)
                draw(job.batch ? GpuUse::inBetween : GpuUse::wide, job.target, target, span.first, span.count, span.key, span.parts,
                    {left, top, right - left, bottom - top});
        }
    }
    // Shows `rect` of `source` (VRAM or a redraw target) in `screen`, at `left` PS1 pixels from its left edge.
    void show(const Screen &screen, SDL_GPUTexture *source, const VramRect &rect, bool rgb24, u32 width, u32 left) {
        SDL_GPURenderPass *pass = passes.getRender(screen.texture, SDL_GPU_LOADOP_CLEAR);
        passes.bindPipeline(displayPipeline);
        const SDL_GPUViewport viewport{static_cast<float>(left * scale), 0.0f, static_cast<float>(width * scale),
            static_cast<float>(screen.height), 0.0f, 1.0f};
        SDL_SetGPUViewport(pass, &viewport);
        const SDL_GPUTextureSamplerBinding texture{source, sampler};
        passes.bindTextures(&texture, 1);
        const DisplayUniforms uniforms{rect.x, rect.y, rect.w, rect.h, rgb24, scale, trueColor, 0};
        passes.pushFragmentUniforms(&uniforms, sizeof uniforms);
        passes.draw(GpuUse::screen, 3, 0);
    }
};
}  // namespace

void Renderer::createObjects() {
    SDL_GPUDevice *device = gpu.device;
    const bool direct = settings.internalScale == 1 && settings.dithering == Dithering::original;
    const SDL_GPUTextureFormat format = settings.dithering == Dithering::off ? trueColorFormat : wordFormat;
    vramTexture = createTexture(device, format, vramWidth * settings.internalScale, vramHeight * settings.internalScale);
    sampleTexture = createTexture(device, format, vramWidth * settings.internalScale, vramHeight * settings.internalScale);
    if (settings.internalScale > 1)
        texelTexture = createTexture(device, format, vramWidth, vramHeight);
    if (!direct) {
        stagingTexture = createTexture(device, wordFormat, vramWidth, vramHeight);
        readbackTexture = createTexture(device, wordFormat, vramWidth, vramHeight);
    }
    SDL_GPUShader *drawVertex = createShader(device, {drawVertexSpirv, drawVertexDxil}, SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    SDL_GPUShader *drawPlainVertex = createShader(device, {drawPlainVertexSpirv, drawPlainVertexDxil},
        SDL_GPU_SHADERSTAGE_VERTEX, 0, 1);
    // By DrawParts: neither, the walk, filtering, both.
    const std::array<ShaderCode, drawParts::count> drawFragments{{{drawPlainFragmentSpirv, drawPlainFragmentDxil},
        {drawWalkFragmentSpirv, drawWalkFragmentDxil}, {drawFilterFragmentSpirv, drawFilterFragmentDxil},
        {drawFragmentSpirv, drawFragmentDxil}}};
    for (u32 parts = 0; parts < drawParts::count; ++parts) {
        SDL_GPUShader *drawFragment = createShader(device, drawFragments[parts], SDL_GPU_SHADERSTAGE_FRAGMENT, 2, 1);
        SDL_GPUShader *vertex = (parts & drawParts::walk) != 0 ? drawVertex : drawPlainVertex;
        for (u32 blend = 0; blend < drawPipeline::mixed; ++blend)
            drawPipelines[parts][blend] = createDrawPipeline(device, vertex, drawFragment, format,
                getBlendState(static_cast<Blend>(blend)));
        drawPipelines[parts][drawPipeline::mixed] = createDrawPipeline(device, vertex, drawFragment, format,
            getMixedBlendState());
        SDL_ReleaseGPUShader(device, drawFragment);
    }
    SDL_ReleaseGPUShader(device, drawVertex);
    SDL_ReleaseGPUShader(device, drawPlainVertex);
    SDL_GPUShader *displayVertex = createShader(device, {displayVertexSpirv, displayVertexDxil}, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    SDL_GPUShader *displayFragment = createShader(device, {displayFragmentSpirv, displayFragmentDxil}, SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    SDL_GPUShader *resampleVertex = createShader(device, {resampleVertexSpirv, resampleVertexDxil},
        SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    SDL_GPUShader *resampleFragment = createShader(device, {resampleFragmentSpirv, resampleFragmentDxil},
        SDL_GPU_SHADERSTAGE_FRAGMENT, 1, 1);
    displayPipeline = createScreenPipeline(device, displayVertex, displayFragment, screenFormat);
    if (!direct) {
        uploadPipeline = createScreenPipeline(device, resampleVertex, resampleFragment, format);
        readbackPipeline = createScreenPipeline(device, resampleVertex, resampleFragment, wordFormat);
    }
    SDL_ReleaseGPUShader(device, displayVertex);
    SDL_ReleaseGPUShader(device, displayFragment);
    SDL_ReleaseGPUShader(device, resampleVertex);
    SDL_ReleaseGPUShader(device, resampleFragment);
    SDL_GPUSamplerCreateInfo info{};
    info.min_filter = SDL_GPU_FILTER_NEAREST;
    info.mag_filter = SDL_GPU_FILTER_NEAREST;
    info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    info.address_mode_u = info.address_mode_v = info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_REPEAT;
    sampler = SDL_CreateGPUSampler(device, &info);
    if (!sampler)
        failGpu("SDL_CreateGPUSampler");
    if (!downloadBuffer)
        downloadBuffer = createTransferBuffer(device, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, vramBytes);
    cleared = false;
}

void Renderer::makeObjects() {
    std::shared_lock device(gpu.deviceMutex);
    if (gpu.lost || vramTexture)
        return;
    try {
        createObjects();
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
    }
}

void Renderer::releaseObjects() {
    SDL_GPUDevice *device = gpu.device;
    heldImages.clear();
    for (SDL_GPUTexture **texture : {&vramTexture, &sampleTexture, &snapshotTexture, &texelTexture, &stagingTexture, &readbackTexture}) {
        if (*texture)
            SDL_ReleaseGPUTexture(device, *texture);
        *texture = nullptr;
    }
    for (SDL_GPUTexture *&texture : redrawTargets) {
        if (texture)
            SDL_ReleaseGPUTexture(device, texture);
        texture = nullptr;
    }
    if (wideCopyTexture)
        SDL_ReleaseGPUTexture(device, wideCopyTexture);
    wideCopyTexture = nullptr;
    heldBatch = 0;
    submitHistory = {};
    wideHashes = {};
    for (auto &pipelines : drawPipelines)
        for (SDL_GPUGraphicsPipeline *&pipeline : pipelines) {
            if (pipeline)
                SDL_ReleaseGPUGraphicsPipeline(device, pipeline);
            pipeline = nullptr;
        }
    for (SDL_GPUGraphicsPipeline **pipeline : {&displayPipeline, &uploadPipeline, &readbackPipeline}) {
        if (*pipeline)
            SDL_ReleaseGPUGraphicsPipeline(device, *pipeline);
        *pipeline = nullptr;
    }
    if (sampler)
        SDL_ReleaseGPUSampler(device, sampler);
    sampler = nullptr;
}

void Renderer::waitForSubmit() {
    SDL_GPUFence *fence = submitFences.front();
    submitFences.pop_front();
    if (!SDL_WaitForGPUFences(gpu.device, true, &fence, 1))
        failGpu("SDL_WaitForGPUFences");
    SDL_ReleaseGPUFence(gpu.device, fence);
}

void Renderer::releaseSubmitFences() {
    for (SDL_GPUFence *fence : submitFences)
        SDL_ReleaseGPUFence(gpu.device, fence);
    submitFences.clear();
}

void Renderer::releaseDevice() {
    SDL_GPUDevice *device = gpu.device;
    releaseSubmitFences();
    releaseObjects();
    for (const ScreenTexture &screen : screenTextures)
        SDL_ReleaseGPUTexture(device, screen.texture);
    screenTextures.clear();
    if (downloadBuffer)
        SDL_ReleaseGPUTransferBuffer(device, downloadBuffer);
    if (uploadBuffer)
        SDL_ReleaseGPUTransferBuffer(device, uploadBuffer);
    for (SDL_GPUBuffer *&buffer : vertexBuffers) {
        if (buffer)
            SDL_ReleaseGPUBuffer(device, buffer);
        buffer = nullptr;
    }
    downloadBuffer = nullptr;
    uploadBuffer = nullptr;
    uploadCapacity = 0;
    vertexCapacities = {};
    shown = {};
    inBetweens = {};
    inBetweenCount = 0;
    display.dropScreens();
    restoreVram = true;
}

Renderer::~Renderer() {
    stopSubmitThread();
    if (gpu.mode == GpuMode::none)
        return;
    gpu.removeUser(this);
    SDL_WaitForGPUIdle(gpu.device);
    releaseDevice();
}

Screen Renderer::getScreen(u32 width) {
    const u32 scale = settings.internalScale;
    const u32 w = width * scale, h = screenHeight * scale;
    // The window may still show the images of the last submit, and keeps at least the last 3 apart.
    const auto reusable = std::ranges::find_if(screenTextures, [&](const ScreenTexture &screen) {
        return screen.width == w && screen.height == h &&
            (!screen.drawn || (screen.submit + 2 <= screenSubmits && screen.image + 3 <= screenImages));
    });
    ScreenTexture &screen = reusable != screenTextures.end()
        ? *reusable
        : screenTextures.emplace_back(createTexture(gpu.device, screenFormat, w, h), w, h);
    screen.submit = screenSubmits;
    screen.image = screenImages++;
    screen.drawn = true;
    return {screen.texture, w, h, screen.image};
}

void Renderer::makeScreens() {
    const u32 width = getScreenWidth(settings.widescreen);
    const u32 w = width * settings.internalScale, h = screenHeight * settings.internalScale;
    // The ring keeps the images of the last two submits, a submit a vblank's frame and its images between frames.
    const std::size_t wanted = std::max(3u, 2 * display.getImagesPerVblank());
    std::size_t made = std::ranges::count_if(screenTextures,
        [&](const ScreenTexture &screen) { return screen.width == w && screen.height == h; });
    for (; made < wanted; ++made)
        screenTextures.emplace_back(createTexture(gpu.device, screenFormat, w, h), w, h);
    if (settings.widescreen != Widescreen::off) {
        getRedrawTarget(0, width);
        getRedrawTarget(1, width);
        if (!wideCopyTexture) {
            const SDL_GPUTextureFormat format = settings.dithering == Dithering::off ? trueColorFormat : wordFormat;
            wideCopyTexture = createTexture(gpu.device, format, width * settings.internalScale, screenHeight * settings.internalScale);
        }
    }
    if (settings.frameInterpolation)
        getRedrawTarget(2, width);
}

SDL_GPUTexture *Renderer::getRedrawTarget(u32 index, u32 width) {
    if (width != redrawWidth) {
        // Images the last submit held draw into these targets.
        std::lock_guard hold(gpu.commandMutex);
        drawHeldImages(nullptr);
        heldBatch = 0;
        for (SDL_GPUTexture *&texture : redrawTargets) {
            if (texture)
                SDL_ReleaseGPUTexture(gpu.device, texture);
            texture = nullptr;
        }
        if (wideCopyTexture)
            SDL_ReleaseGPUTexture(gpu.device, wideCopyTexture);
        wideCopyTexture = nullptr;
        redrawWidth = width;
    }
    SDL_GPUTexture *&texture = redrawTargets[index];
    if (!texture) {
        const SDL_GPUTextureFormat format = settings.dithering == Dithering::off ? trueColorFormat : wordFormat;
        texture = createTexture(gpu.device, format, width * settings.internalScale, screenHeight * settings.internalScale);
        if (index < wideHashes.size())
            wideHashes[index] = 0;
    }
    return texture;
}

// The first upload and vertex buffers hold a scene load (a battle's first frame: 4.9 MB of vertices), so a buffer
// is not made again mid-game, which took 7 ms on dzn and 1.5 ms on an RTX 3050.
constexpr u32 firstBufferBytes = 8 << 20;

std::vector<u32> Renderer::stageUploads(std::span<const DrawVertex> vertices, std::span<const Transfer> transfers) {
    SDL_GPUDevice *device = gpu.device;
    const u32 vertexBytes = static_cast<u32>(vertices.size() * sizeof(DrawVertex));
    std::vector<u32> offsets(transfers.size());
    u32 size = vertexBytes;
    for (std::size_t i = 0; i < transfers.size(); ++i) {
        offsets[i] = size;
        if (transfers[i].kind == Transfer::Kind::upload)
            size += static_cast<u32>(transfers[i].rect.w * transfers[i].rect.h * sizeof(u16));
    }
    if (!size)
        return offsets;
    if (size > uploadCapacity) {
        if (uploadBuffer)
            SDL_ReleaseGPUTransferBuffer(device, uploadBuffer);
        uploadCapacity = std::max({size, uploadCapacity * 2, firstBufferBytes});
        uploadBuffer = createTransferBuffer(device, SDL_GPU_TRANSFERBUFFERUSAGE_UPLOAD, uploadCapacity);
    }
    SDL_GPUBuffer *&vertexBuffer = vertexBuffers[vertexBufferIndex];
    u32 &vertexCapacity = vertexCapacities[vertexBufferIndex];
    if (vertexBytes > vertexCapacity) {
        if (vertexBuffer)
            SDL_ReleaseGPUBuffer(device, vertexBuffer);
        vertexCapacity = std::max({vertexBytes, vertexCapacity * 2, firstBufferBytes});
        SDL_GPUBufferCreateInfo info{};
        info.usage = SDL_GPU_BUFFERUSAGE_VERTEX;
        info.size = vertexCapacity;
        vertexBuffer = SDL_CreateGPUBuffer(device, &info);
        if (!vertexBuffer)
            failGpu("SDL_CreateGPUBuffer");
    }
    auto *mapped = static_cast<u8 *>(SDL_MapGPUTransferBuffer(device, uploadBuffer, true));
    if (!mapped)
        failGpu("SDL_MapGPUTransferBuffer");
    if (vertexBytes)
        std::memcpy(mapped, vertices.data(), vertexBytes);
    for (std::size_t i = 0; i < transfers.size(); ++i) {
        const Transfer &transfer = transfers[i];
        if (transfer.kind == Transfer::Kind::upload)
            copyFlippingMask(reinterpret_cast<u16 *>(mapped + offsets[i]), transfer.pixels);
    }
    SDL_UnmapGPUTransferBuffer(device, uploadBuffer);
    return offsets;
}

void Renderer::addRedrawJobs(std::vector<RedrawJob> &jobs, u32 &inBetweenCount, bool newFrame, u32 vblanks,
    Display::Clock::time_point now, bool still) {
    const bool wide = settings.widescreen != Widescreen::off;
    const u32 width = getScreenWidth(settings.widescreen);
    const ScreenLookup lookup{nullptr, settings.geometryPrecision == GeometryPrecision::subpixel,
        settings.textureFiltering == TextureFiltering::bilinear};
    for (u64 serial = redraw->serial < Redraw::frameCount ? 1 : redraw->serial - Redraw::frameCount + 1;
         serial <= redraw->serial; ++serial) {
        KeptFrame *kept = redraw->getFrame(serial);
        if (!kept || kept->paired == kept->draws.size())
            continue;
        const u32 from = kept->paired;
        kept->paired = static_cast<u32>(kept->draws.size());
        // Only a whole 320x240 frame is drawn again; others show as VRAM has them.
        if (!kept->clean || kept->area.w != static_cast<s32>(screenWidth) || kept->area.h < static_cast<s32>(screenHeight))
            continue;
        redraw->pairDraws(*kept, from);
        if (serial == redraw->serial)
            display.finishFrame(serial, vblanks);
        const s32 originX = kept->area.x - static_cast<s32>(width - screenWidth) / 2, originY = kept->area.y;
        if (wide) {
            RedrawJob &job = jobs.emplace_back();
            job.target = getRedrawTarget(serial % 2, width);
            job.originX = originX;
            job.originY = originY;
            job.width = width;
            redraw->buildImage(*kept, from, 1.0f, false, lookup, originX, originY, width, true, vertices, job.spans);
            job.whole = from == 0;
            if (from == 0)
                kept->wide = true;
            redraw->wideFrames[serial % 2] = serial;
        }
        if (still || !settings.frameInterpolation || serial != redraw->serial || !redraw->hasMotion(*kept))
            continue;
        inBetweenCount = display.getInBetweenTimes(newFrame, vblanks, now, inBetweenTimes);
        ++inBetweenBatches;
        s32 left = 0x7FFF, top = 0x7FFF, right = -0x8000, bottom = -0x8000;
        bool moves3d = false;
        for (u32 i = 0; i < inBetweenCount; ++i) {
            RedrawJob &job = jobs.emplace_back();
            job.originX = originX;
            job.originY = originY;
            job.width = width;
            job.batch = inBetweenBatches;
            const VramRect moving = redraw->buildImage(*kept, 0, inBetweenTimes[i].position, true, lookup, originX,
                originY, width, wide, vertices, job.spans, &moves3d);
            if (moving.w > 0 && moving.h > 0) {
                left = std::min(left, moving.x);
                top = std::min(top, moving.y);
                right = std::max(right, moving.x + moving.w);
                bottom = std::max(bottom, moving.y + moving.h);
            }
        }
        SDL_GPUTexture *frameTarget = wide && kept->wide && redraw->wideFrames[serial % 2] == serial && !moves3d
            ? redrawTargets[serial % 2]
            : nullptr;
        for (RedrawJob &job : std::span(jobs).last(inBetweenCount)) {
            if (left < right && top < bottom)
                job.moving = {left, top, right - left, bottom - top};
            job.frameTarget = frameTarget;
        }
    }
}

void Renderer::dropCommands() {
    presents += std::ranges::count(entries, Entry::Kind::present, &Entry::kind);
    entries.clear();
    sampleChanges.clear();
    vertices.clear();
    transfers.clear();
    runStart = 0;
    vertexRuns.clear();
    verticesSplit = false;
    resetSubmitRecord();
}

void Renderer::dropWork() {
    SubmitWork &work = submitWork;
    presents += std::ranges::count(work.entries, Entry::Kind::present, &Entry::kind);
    work.entries.clear();
    work.sampleChanges.clear();
    work.vertices.clear();
    work.transfers.clear();
    work.jobs.clear();
}

std::shared_lock<std::shared_mutex> Renderer::lockDevice() {
    if (gpu.mode == GpuMode::none) {
        dropCommands();
        return {};
    }
    if (gpu.lost && !gpu.windowRecreates)
        gpu.recreate();
    std::shared_lock device(gpu.deviceMutex);
    // Beside a window, the window thread replaces a lost device; the frames until then are not drawn.
    if (gpu.lost) {
        dropCommands();
        return {};
    }
    return device;
}

void Renderer::runTakenWork() {
    std::shared_lock device(gpu.deviceMutex);
    // A device replaced since the work was taken: the next submit uploads the CPU copy of VRAM.
    if (gpu.lost || restoreVram) {
        dropWork();
        return;
    }
    try {
        runWork(false);
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
        dropWork();
    }
}

void Renderer::submit(bool download, const VramRect &area) {
    // Whole cells, so the cells stale there are all read.
    downloadArea = clipRect(area);
    if (downloadArea.w && downloadArea.h) {
        const s32 right = (downloadArea.x + downloadArea.w + 15) & ~15;
        downloadArea.x &= ~15;
        downloadArea.w = right - downloadArea.x;
    }
    if (entries.empty() && !download)
        return;
    const StallTimer timer(download ? StallKind::readback : StallKind::submit);
    std::shared_lock device = lockDevice();
    if (!device)
        return;
    try {
        takeWork(download, display.vblanks.load(std::memory_order_relaxed));
        runWork(download);
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
        dropCommands();
        dropWork();
    }
}

void Renderer::takeWork(bool download, u32 vblanks) {
    sortVertices();
    if (restoreVram) {
        restoreVram = false;
        resetRedraw();
        // VRAM as the CPU copy has it, then the recorded commands. Pixels drawn before the loss are gone where the
        // CPU copy does not have them; the game draws its frames again.
        Transfer transfer;
        transfer.kind = Transfer::Kind::upload;
        transfer.rect = {0, 0, vramWidth, vramHeight};
        transfer.pixels = vram;
        transfers.push_back(std::move(transfer));
        Entry upload;
        upload.kind = Entry::Kind::transfer;
        upload.first = static_cast<u32>(transfers.size() - 1);
        Entry refresh;
        refresh.kind = Entry::Kind::refresh;
        refresh.tiles.set();
        entries.insert(entries.begin(), {upload, refresh});
        for (Entry &entry : entries)
            entry.frame = 0;
        submitRecord.repeatable = false;
    }
    if (!vramTexture)
        createObjects();
    makeScreens();
    SubmitWork &work = submitWork;
    std::vector<RedrawJob> &jobs = work.jobs;
    jobs.clear();
    u32 inBetweenTotal = 0;
    // The frame's place and its images' times come from one time, so the images fall on the window's slots.
    const Display::Clock::time_point now = Display::Clock::now();
    // A submit that repeats an earlier one, with what it reads unchanged, would leave VRAM as it is: only its presents
    // run. When the submit before repeated one too, the picture stands still and gets no images between frames.
    const bool vramWork =
        !std::ranges::all_of(entries, [](const Entry &entry) { return entry.kind == Entry::Kind::present; });
    if (vramWork) {
        submitRecord.hash = hashSubmit();
        submitRecord.repeats = cleared ? submitHistory.findRepeat(submitRecord) : 0;
    }
    bool skip = submitRecord.repeats != 0;
    const bool still = skip && !submitHistory.records.empty() && submitHistory.records.back().repeats;
    if (keepsFrames()) {
        addRedrawJobs(jobs, inBetweenTotal, std::ranges::count(entries, Entry::Kind::present, &Entry::kind) != 0,
            vblanks, now, still);
        // A wide target that holds the same whole frame job from the repeated submit keeps it.
        std::erase_if(jobs, [&](const RedrawJob &job) {
            if (job.batch)
                return false;
            const u32 index = job.target == redrawTargets[0] ? 0 : 1;
            const u64 hash = job.whole ? hashJob(job) : 0;
            const bool kept = skip && hash && hash == wideHashes[index] && wideSerials[index] == submitRecord.repeats;
            wideHashes[index] = hash;
            wideSerials[index] = vramWork ? submitHistory.serial + 1 : 0;
            return kept;
        });
        // A screen copy of a frame not drawn wide leaves the wide copy as it is.
        for (Transfer &transfer : transfers)
            if (transfer.wideSerial && redraw->wideFrames[transfer.wideSerial % 2] != transfer.wideSerial)
                transfer.wideSerial = 0;
        // The jobs left draw from the sample copy as the submit leaves it.
        if (skip && !jobs.empty() && !canHoldImages(jobs))
            skip = false;
    }
    if (skip) {
        ++skippedSubmits;
        transfers.clear();
        if (jobs.empty())
            vertices.clear();
    }
    // With the window's slots, the images between frames are drawn when shown, unless the entries after one of their
    // draws change what it samples. A readback may come before new objects, so it holds none.
    const bool hold = inBetweenTotal && !download && display.hasSlots() &&
        canHoldImages(std::span(jobs).last(inBetweenTotal));
    // Held images take turns in one target, each drawn only where the images of its batch differ.
    for (u32 i = 0; i < inBetweenTotal; ++i) {
        RedrawJob &job = jobs[jobs.size() - inBetweenTotal + i];
        job.target = getRedrawTarget(hold ? 2 : 2 + i, job.width);
    }
    // The images between frames draw the same draws moved, so the first one's samples are all of theirs.
    if (hold)
        work.sampled = getSampledCells(jobs[jobs.size() - inBetweenTotal]);
    // Whether each present shows the wide frame, as the kept frames are now: the game may start the next one.
    for (Entry &entry : entries)
        if (entry.kind == Entry::Kind::present) {
            const KeptFrame *kept = entry.frame ? redraw->getFrame(entry.frame) : nullptr;
            entry.wide = settings.widescreen != Widescreen::off && kept && kept->wide &&
                redraw->wideFrames[entry.frame % 2] == entry.frame &&
                entry.display.rect.w == static_cast<s32>(screenWidth);
        }
    if (vramWork)
        submitHistory.add(submitRecord, skip);
    resetSubmitRecord();
    work.inBetweenTotal = inBetweenTotal;
    work.skip = skip;
    work.hold = hold;
    work.now = now;
    work.vblanks = vblanks;
    std::swap(work.entries, entries);
    std::swap(work.sampleChanges, sampleChanges);
    std::swap(work.vertices, vertices);
    std::swap(work.transfers, transfers);
    entries.clear();
    sampleChanges.clear();
    vertices.clear();
    transfers.clear();
    runStart = 0;
    vertexRuns.clear();
    verticesSplit = false;
}

void Renderer::runWork(bool download) {
    SubmitWork &work = submitWork;
    const std::vector<Entry> &entries = work.entries;
    const std::vector<Transfer> &transfers = work.transfers;
    std::vector<RedrawJob> &jobs = work.jobs;
    const u32 inBetweenTotal = work.inBetweenTotal;
    const bool skip = work.skip, hold = work.hold;
    const Display::Clock::time_point now = work.now;
    {
        std::lock_guard commands(gpu.commandMutex);
        drawBrokenHeldImages(download, work.sampleChanges);
    }
    ++submitCount;
    GpuCounts::add(gpu.counts.submits);
    vertexBufferIndex ^= 1;
    SDL_GPUDevice *device = gpu.device;
    const u32 scale = settings.internalScale;
    const bool trueColor = settings.dithering == Dithering::off;
    const std::size_t burstJobs = hold ? jobs.size() - inBetweenTotal : jobs.size();
    const std::vector<u32> offsets = stageUploads(work.vertices, transfers);
    // The frame counts as set when its commands are ready, so the wait adds nothing to the delay.
    const Display::Clock::duration waited = download ? Display::Clock::duration{} : display.waitForPresent();
    std::unique_lock commandLock(gpu.commandMutex);
    if (inBetweenTotal && !hold)
        heldBatch = 0;
    // A held image drawn after this submit finds another frame in its frame target.
    for (HeldImage &image : heldImages)
        if (std::ranges::contains(std::span(jobs).first(burstJobs), image.job.frameTarget, &RedrawJob::target))
            image.job.frameTarget = nullptr;
    Passes passes(gpu.counts);
    passes.commands = SDL_AcquireGPUCommandBuffer(device);
    if (!passes.commands)
        failGpu("SDL_AcquireGPUCommandBuffer");
    if (!cleared) {
        passes.getRender(vramTexture, SDL_GPU_LOADOP_CLEAR, vramClear);
        passes.getRender(sampleTexture, SDL_GPU_LOADOP_CLEAR, vramClear);
        if (texelTexture)
            passes.getRender(texelTexture, SDL_GPU_LOADOP_CLEAR, vramClear);
        passes.end();
        cleared = true;
    }
    if (!work.vertices.empty()) {
        const SDL_GPUTransferBufferLocation source{uploadBuffer, 0};
        const SDL_GPUBufferRegion destination{vertexBuffers[vertexBufferIndex], 0,
            static_cast<u32>(work.vertices.size() * sizeof(DrawVertex))};
        SDL_UploadToGPUBuffer(passes.getCopy(), &source, &destination, true);
        GpuCounts::add(gpu.counts.uploads);
        GpuCounts::add(gpu.counts.uploadBytes, destination.size);
    }
    // Draws a 1x texture into a target of another scale, the target's pixels in `rect` (in the target's pixels).
    const auto resample = [&](SDL_GPUTexture *source, SDL_GPUTexture *target, SDL_GPUGraphicsPipeline *pipeline,
                              const VramRect &rect, const ResampleUniforms &uniforms) {
        passes.getRender(target, SDL_GPU_LOADOP_LOAD);
        passes.bindPipeline(pipeline);
        passes.setScissor(rect);
        const SDL_GPUTextureSamplerBinding texture{source, sampler};
        passes.bindTextures(&texture, 1);
        passes.pushFragmentUniforms(&uniforms, sizeof uniforms);
        passes.draw(GpuUse::resample, 3, 0);
    };
    // The texel copy of `rect` (VRAM pixels) after the sample copy changed there.
    const auto updateTexels = [&](const VramRect &rect) {
        if (texelTexture)
            resample(sampleTexture, texelTexture, uploadPipeline, rect, {scale, 1, 0, 0});
    };
    std::vector<VramRect> refreshed;
    Draws draws{passes, vertexBuffers[vertexBufferIndex], sampleTexture, texelTexture ? texelTexture : sampleTexture,
        sampler, drawPipelines, displayPipeline, scale, trueColor, wideCopyTexture};
    const u32 screenWide = getScreenWidth(settings.widescreen);
    Screen screen;
    u64 screenFrame = 0;
    for (u32 index = 0; index < entries.size(); ++index) {
        const Entry &entry = entries[index];
        // A skipped submit runs only its presents.
        switch (entry.kind) {
        case Entry::Kind::draw:
            if (!skip)
                draws.draw(GpuUse::vram, vramTexture, TargetUniforms{scale}, entry.first, entry.count, entry.key,
                    entry.parts, entry.key.area);
            break;
        case Entry::Kind::transfer: {
            if (skip)
                break;
            const Transfer &transfer = transfers[entry.first];
            if (transfer.kind == Transfer::Kind::copy) {
                // Through the sample copy, since a copy within one texture may not overlap. The sample copy then holds
                // the source as VRAM does.
                const VramRect source = scaleRect(transfer.source, scale), rect = scaleRect(transfer.rect, scale);
                passes.copyTexture(vramTexture, source, sampleTexture, source.x, source.y);
                passes.copyTexture(sampleTexture, source, vramTexture, rect.x, rect.y);
                updateTexels(transfer.source);
                if (transfer.wideSerial && wideCopyTexture) {
                    const VramRect wide = scaleRect(transfer.wideRect, scale);
                    passes.copyTexture(redrawTargets[transfer.wideSerial % 2], wide, wideCopyTexture, wide.x, wide.y);
                }
                break;
            }
            SDL_GPUTextureTransferInfo source{};
            source.transfer_buffer = uploadBuffer;
            source.offset = offsets[entry.first];
            source.pixels_per_row = static_cast<u32>(transfer.rect.w);
            source.rows_per_layer = static_cast<u32>(transfer.rect.h);
            // The 1x words go to VRAM, or to staging and from there to each texture pixel of their VRAM pixels.
            const SDL_GPUTextureRegion destination = getRegion(stagingTexture ? stagingTexture : vramTexture, transfer.rect);
            SDL_UploadToGPUTexture(passes.getCopy(), &source, &destination, false);
            GpuCounts::add(gpu.counts.uploads);
            GpuCounts::add(gpu.counts.uploadBytes, static_cast<u64>(transfer.rect.w) * transfer.rect.h * sizeof(u16));
            if (stagingTexture)
                resample(stagingTexture, vramTexture, uploadPipeline, scaleRect(transfer.rect, scale),
                    {1, scale, !trueColor, 0});
            break;
        }
        case Entry::Kind::snapshotTake:
            if (!snapshotTexture)
                snapshotTexture = createTexture(device, trueColor ? trueColorFormat : wordFormat,
                    vramWidth * scale, vramHeight * scale);
            passes.copyTexture(vramTexture, scaleRect({0, 0, vramWidth, vramHeight}, scale), snapshotTexture, 0, 0);
            break;
        case Entry::Kind::snapshotRestore:
            if (snapshotTexture)
                passes.copyTexture(snapshotTexture, scaleRect({0, 0, vramWidth, vramHeight}, scale), vramTexture, 0, 0);
            break;
        case Entry::Kind::refresh: {
            if (skip)
                break;
            ++refreshes;
            // One copy per run of stale tiles in a tile row.
            for (u32 row = 0; row < tileCount / tileColumns; ++row)
                for (u32 column = 0; column < tileColumns;) {
                    if (!entry.tiles[row * tileColumns + column]) {
                        ++column;
                        continue;
                    }
                    const u32 start = column;
                    while (column < tileColumns && entry.tiles[row * tileColumns + column])
                        ++column;
                    const VramRect rect = scaleRect({static_cast<s32>(start * tileSize), static_cast<s32>(row * tileSize),
                        static_cast<s32>((column - start) * tileSize), static_cast<s32>(tileSize)}, scale);
                    passes.copyTexture(vramTexture, rect, sampleTexture, rect.x, rect.y);
                    refreshed.push_back({static_cast<s32>(start * tileSize), static_cast<s32>(row * tileSize),
                        static_cast<s32>((column - start) * tileSize), static_cast<s32>(tileSize)});
                }
            for (const VramRect &rect : refreshed)
                updateTexels(rect);
            refreshed.clear();
            break;
        }
        case Entry::Kind::present: {
            ++presents;
            screen = getScreen(screenWide);
            screenFrame = entry.frame;
            if (!entry.display.enabled) {
                passes.getRender(screen.texture, SDL_GPU_LOADOP_CLEAR);
                break;
            }
            // The wide frame when it was drawn whole, else VRAM's display area in the middle.
            if (entry.wide)
                draws.show(screen, redrawTargets[entry.frame % 2], {0, 0, static_cast<s32>(screenWide), screenHeight},
                    false, screenWide, 0);
            else
                draws.show(screen, vramTexture, entry.display.rect, entry.display.rgb24, screenWidth,
                    (screenWide - screenWidth) / 2);
            break;
        }
        }
        if (burstJobs && (index + 1 == entries.size() || entries[index + 1].kind != Entry::Kind::draw))
            for (std::size_t job = 0; job < burstJobs; ++job)
                draws.drawJob(jobs[job], index);
    }
    // A submit without a present keeps the last images between frames for the screen dumps.
    if (screen.texture || inBetweenTotal)
        inBetweenCount = 0;
    for (u32 i = 0; i < inBetweenTotal; ++i) {
        RedrawJob &job = jobs[jobs.size() - inBetweenTotal + i];
        inBetweens[i] = getScreen(job.width);
        if (hold) {
            HeldImage &image = heldImages.emplace_back(std::move(job), inBetweens[i], static_cast<u32>(entries.size() - 1));
            image.vertexBuffer = vertexBuffers[vertexBufferIndex];
            image.submit = submitCount;
            image.sampled = work.sampled;
        } else
            draws.show(inBetweens[i], job.target, {0, 0, static_cast<s32>(job.width), screenHeight}, false, job.width,
                0);
        ++inBetweenCount;
        ++inBetweensDrawn;
    }
    if (download) {
        // The readback texture gets the top left texture pixel of each VRAM pixel, the value the PS1 has there.
        if (readbackTexture)
            resample(vramTexture, readbackTexture, readbackPipeline, downloadArea, {scale, 1, 1, 0});
        const SDL_GPUTextureRegion source = getRegion(readbackTexture ? readbackTexture : vramTexture, downloadArea);
        SDL_GPUTextureTransferInfo destination{};
        destination.transfer_buffer = downloadBuffer;
        SDL_DownloadFromGPUTexture(passes.getCopy(), &source, &destination);
    }
    passes.end();
    if (gpuLog)
        writeGpuLog(gpuLog, screen.texture ? "S" : "s", gpu.counts.read(), gpuLogged);
    if (screen.texture || inBetweenTotal) {
        std::erase_if(screenTextures, [&](const ScreenTexture &each) {
            const bool unused = (each.width != screenWide * scale || each.height != screenHeight * scale) &&
                each.submit + screenKeepSubmits < screenSubmits;
            if (unused)
                SDL_ReleaseGPUTexture(gpu.device, each.texture);
            return unused;
        });
        ++screenSubmits;
    }
    if (!download) {
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(passes.commands);
        if (!fence)
            failGpu("SDL_SubmitGPUCommandBufferAndAcquireFence");
        submitFences.push_back(fence);
        if (submitFences.size() > maxQueuedSubmits) {
            commandLock.unlock();
            waitForSubmit();
            commandLock.lock();
        }
    } else {
        SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(passes.commands);
        if (!fence)
            failGpu("SDL_SubmitGPUCommandBufferAndAcquireFence");
        commandLock.unlock();
        if (!SDL_WaitForGPUFences(device, true, &fence, 1))
            failGpu("SDL_WaitForGPUFences");
        SDL_ReleaseGPUFence(device, fence);
        releaseSubmitFences();
        const void *mapped = SDL_MapGPUTransferBuffer(device, downloadBuffer, false);
        if (!mapped)
            failGpu("SDL_MapGPUTransferBuffer");
        for (s32 y = 0; y < downloadArea.h; ++y)
            copyFlippingMask(&vram[(downloadArea.y + y) * vramWidth + downloadArea.x],
                std::span(static_cast<const u16 *>(mapped) + y * downloadArea.w, downloadArea.w));
        SDL_UnmapGPUTransferBuffer(device, downloadBuffer);
        shadowStaleCells.take(downloadArea);
        ++readbacks;
    }
    if (screen.texture) {
        shown = screen;
        // A kept frame's due comes from its finish; the time it is set tells the delay how long frames take.
        display.setScreen(screen, work.vblanks,
            screenFrame && display.hasSlots() ? Display::Clock::now() - waited : now, screenFrame);
    }
    if (inBetweenTotal)
        display.setInBetweens(std::span(inBetweens.data(), inBetweenCount),
            std::span(inBetweenTimes.data(), inBetweenCount), Display::Clock::now() - waited);
    work.entries.clear();
    work.sampleChanges.clear();
    work.vertices.clear();
    work.transfers.clear();
    work.jobs.clear();
}

bool Renderer::canHoldImages(std::span<const RedrawJob> images) const {
    // The wide copy may change in this submit or the next.
    if (std::ranges::any_of(images, [](const RedrawJob &job) {
            return std::ranges::any_of(job.spans, [](const RedrawSpan &span) { return span.key.wideCopy; });
        }))
        return false;
    if (sampleChanges.empty())
        return true;
    // Each draw's page and CLUT once: the images draw the same draws moved.
    struct Sampled {
        u32 entry, page, clut;
        auto operator<=>(const Sampled &) const = default;
    };
    std::vector<Sampled> sampled;
    const u32 lastChange = sampleChanges.back().entry;
    for (const RedrawJob &job : images)
        for (const RedrawSpan &span : job.spans) {
            if (span.entry >= lastChange)
                continue;
            for (u32 i = span.first; i < span.first + span.count; ++i) {
                const DrawVertex &vertex = vertices[i];
                if (!(vertex.flags & vertexFlags::textured))
                    continue;
                const Sampled each{span.entry, vertex.page, vertex.clut};
                if (sampled.empty() || sampled.back() != each)
                    sampled.push_back(each);
            }
        }
    std::ranges::sort(sampled);
    sampled.erase(std::ranges::unique(sampled).begin(), sampled.end());
    for (const Sampled &each : sampled) {
        Command command;
        setSampledArea(command, each.page, each.clut);
        for (const SampleChange &change : sampleChanges)
            if (change.entry > each.entry && (change.cells.any(command.page) || change.cells.any(command.clut)))
                return false;
    }
    return true;
}

CellMask Renderer::getSampledCells(const RedrawJob &job) const {
    CellMask cells;
    u32 page = ~0u, clut = ~0u;
    for (const RedrawSpan &span : job.spans)
        for (u32 i = span.first; i < span.first + span.count; ++i) {
            const DrawVertex &vertex = vertices[i];
            if (!(vertex.flags & vertexFlags::textured) || (vertex.page == page && vertex.clut == clut))
                continue;
            page = vertex.page;
            clut = vertex.clut;
            Command command;
            setSampledArea(command, page, clut);
            cells.set(command.page);
            cells.set(command.clut);
        }
    return cells;
}

void Renderer::drawBrokenHeldImages(bool download, std::span<const SampleChange> sampleChanges) {
    std::erase_if(heldImages, [&](const HeldImage &image) { return image.drawn || !display.isWaiting(image.screen); });
    const auto canWait = [&](const HeldImage &image) {
        return image.submit == submitCount && std::ranges::none_of(sampleChanges,
            [&](const SampleChange &change) { return change.cells.any(image.sampled); });
    };
    if (download || !std::ranges::all_of(heldImages, canWait))
        drawHeldImages(nullptr);
}

void Renderer::drawHeldImages(SDL_GPUTexture *only) {
    const auto isDrawn = [&](const HeldImage &image) { return image.drawn || (only && image.screen.texture != only); };
    if (std::ranges::all_of(heldImages, isDrawn)) {
        if (!only)
            heldImages.clear();
        return;
    }
    Passes passes(gpu.counts);
    passes.commands = SDL_AcquireGPUCommandBuffer(gpu.device);
    if (!passes.commands)
        failGpu("SDL_AcquireGPUCommandBuffer");
    Draws draws{passes, nullptr, sampleTexture, texelTexture ? texelTexture : sampleTexture, sampler,
        drawPipelines, displayPipeline, settings.internalScale, settings.dithering == Dithering::off, wideCopyTexture};
    for (HeldImage &image : heldImages)
        if (!isDrawn(image)) {
            draws.vertexBuffer = image.vertexBuffer;
            // The first image of a batch starts from the frame it ends at when the target still holds it.
            const bool fromFrame = image.job.batch != heldBatch && image.job.frameTarget;
            if (fromFrame)
                passes.copyTexture(image.job.frameTarget,
                    scaleRect({0, 0, static_cast<s32>(image.job.width), screenHeight}, settings.internalScale),
                    image.job.target, 0, 0);
            draws.drawJob(image.job, image.lastEntry,
                image.job.batch == heldBatch || fromFrame ? &image.job.moving : nullptr);
            heldBatch = image.job.batch;
            draws.show(image.screen, image.job.target, {0, 0, static_cast<s32>(image.job.width), screenHeight}, false,
                image.job.width, 0);
            image.drawn = true;
        }
    passes.end();
    if (!only)
        heldImages.clear();
    if (!SDL_SubmitGPUCommandBuffer(passes.commands))
        failGpu("SDL_SubmitGPUCommandBuffer");
}

void Renderer::drawHeldImage(const Screen &screen) {
    if (gpu.mode == GpuMode::none || !screen.texture)
        return;
    std::shared_lock device(gpu.deviceMutex);
    if (gpu.lost)
        return;
    try {
        std::lock_guard hold(gpu.commandMutex);
        drawHeldImages(screen.texture);
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
    }
}

std::vector<u32> Renderer::readScreen(Screen &screen) {
    waitForSubmitThread();
    std::shared_lock device(gpu.deviceMutex);
    screen = shown;
    if (!shown.texture)
        return {};
    try {
        std::lock_guard hold(gpu.commandMutex);
        return readTexture(gpu.device, shown.texture, shown.width, shown.height);
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
        return {};
    }
}

void writeScreen(Renderer &renderer, const std::string &path) {
    Screen screen;
    const std::vector<u32> pixels = renderer.readScreen(screen);
    if (!pixels.empty())
        writePng(path, pixels, screen.width, screen.height);
}

void writeInBetweens(Renderer &renderer, const std::string &prefix) {
    renderer.waitForSubmitThread();
    Gpu &gpu = renderer.gpu;
    std::shared_lock device(gpu.deviceMutex);
    try {
        {
            std::lock_guard hold(gpu.commandMutex);
            renderer.drawHeldImages(nullptr);
        }
        for (u32 i = 0; i < renderer.inBetweenCount; ++i) {
            const Screen &screen = renderer.inBetweens[i];
            std::unique_lock hold(gpu.commandMutex);
            const std::vector<u32> pixels = readTexture(gpu.device, screen.texture, screen.width, screen.height);
            hold.unlock();
            writePng(prefix + "-" + std::to_string(i + 1) + ".png", pixels, screen.width, screen.height);
        }
    } catch (const GpuLost &lost) {
        gpu.setLost(lost);
    }
}
}
