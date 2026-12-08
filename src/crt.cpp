// Real CRT Phosphor v1.4.3 by gunkun (src/shaders/crt/LICENSE.txt): its slang passes ported to HLSL,
// drawn after the overscan crop and brightness.
#include "crt.h"
#include "display.h"
#include "present.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <cmath>

namespace smt {
namespace {
constexpr u8 vertexSpirv[] = {
#embed "resample.vert.spv"
};
constexpr u8 vertexDxil[] = {
#embed "resample.vert.dxil"
};
constexpr u8 boxRowsSpirv[] = {
#embed "crt_box_rows.frag.spv"
};
constexpr u8 boxRowsDxil[] = {
#embed "crt_box_rows.frag.dxil"
};
constexpr u8 boxSpirv[] = {
#embed "crt_box.frag.spv"
};
constexpr u8 boxDxil[] = {
#embed "crt_box.frag.dxil"
};
constexpr u8 softSpirv[] = {
#embed "crt_soft.frag.spv"
};
constexpr u8 softDxil[] = {
#embed "crt_soft.frag.dxil"
};
constexpr u8 kernSpirv[] = {
#embed "crt_kern.frag.spv"
};
constexpr u8 kernDxil[] = {
#embed "crt_kern.frag.dxil"
};
constexpr u8 signalSpirv[] = {
#embed "crt_signal.frag.spv"
};
constexpr u8 signalDxil[] = {
#embed "crt_signal.frag.dxil"
};
constexpr u8 verticalBlurSpirv[] = {
#embed "crt_vblur.frag.spv"
};
constexpr u8 verticalBlurDxil[] = {
#embed "crt_vblur.frag.dxil"
};
constexpr u8 glowHSpirv[] = {
#embed "crt_glow_h.frag.spv"
};
constexpr u8 glowHDxil[] = {
#embed "crt_glow_h.frag.dxil"
};
constexpr u8 glowVSpirv[] = {
#embed "crt_glow_v.frag.spv"
};
constexpr u8 glowVDxil[] = {
#embed "crt_glow_v.frag.dxil"
};
constexpr u8 beamSpirv[] = {
#embed "crt_beam.frag.spv"
};
constexpr u8 beamDxil[] = {
#embed "crt_beam.frag.dxil"
};
constexpr u8 rgbSpirv[] = {
#embed "crt_rgb.frag.spv"
};
constexpr u8 rgbDxil[] = {
#embed "crt_rgb.frag.dxil"
};
constexpr u8 postSpirv[] = {
#embed "crt_post.frag.spv"
};
constexpr u8 postDxil[] = {
#embed "crt_post.frag.dxil"
};
constexpr u8 postKeptSpirv[] = {
#embed "crt_post_kept.frag.spv"
};
constexpr u8 postKeptDxil[] = {
#embed "crt_post_kept.frag.dxil"
};

struct PassShader {
    ShaderCode code;
    u32 samplers;
};

// By CrtPass. Signal, beam and post read a second texture.
const std::array<PassShader, static_cast<size_t>(CrtPass::count)> passShaders = {{
    {{boxRowsSpirv, boxRowsDxil}, 1},
    {{boxSpirv, boxDxil}, 1},
    {{softSpirv, softDxil}, 1},
    {{kernSpirv, kernDxil}, 1},
    {{signalSpirv, signalDxil}, 2},
    {{verticalBlurSpirv, verticalBlurDxil}, 1},
    {{glowHSpirv, glowHDxil}, 1},
    {{glowVSpirv, glowVDxil}, 1},
    {{beamSpirv, beamDxil}, 2},
    {{rgbSpirv, rgbDxil}, 1},
    {{postSpirv, postDxil}, 2},
    {{postKeptSpirv, postKeptDxil}, 2},
}};

// The shader's own render target formats: float where its preset asks for a float framebuffer.
constexpr SDL_GPUTextureFormat unormFormat = SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM;
constexpr SDL_GPUTextureFormat floatFormat = SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT;
// The box rows' sums of up to 8 squares, full precision.
constexpr SDL_GPUTextureFormat sumFormat = SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT;
// The kern pass's weights: tap offsets -32 to 95.
constexpr u32 weightCount = 128;
constexpr u32 maxBlurTaps = 26;
constexpr u32 maxBlurRadius = 24;
constexpr float minBlurWeight = 0.001f;
constexpr float minSoftAll = 0.01f;
constexpr u32 fourKMinHeight = 1620;

// real-crt-phosphor.slangp's values (params.inc).
constexpr CrtParameters baseParameters = {.softAll = 0.0f, .lumaBlur = 0.15f, .lumaTail = 0.3f, .peaking = 0.15f,
    .chromaBlur = 0.3f, .chromaTail = 0.6f, .saturation = 1.3f, .hue = 0.0f, .levelBlack = 0.0f, .levelWhite = 0.96f,
    .curveLow = 0.55f, .curveHigh = 0.3f, .gammaIn = 1.0f, .whiteRed = 0.79f, .whiteGreen = 0.83f, .whiteBlue = 0.91f,
    .verticalBlur = 0.0f, .beamDark = 0.18f, .beamBright = 0.32f, .glow = 0.12f, .glowRadius = 0.8f, .maskPitch = 0.0f,
    .maskSize = 1.0f, .stripeDark = 0.45f, .stripeBright = 2.2f, .stripeEdge = 0.7f, .meltStart = 0.3f,
    .meltEnd = 0.7f, .meltDark = 0.03f, .meltBright = 0.6f, .meltBlob = 0.38f, .converge = 0.0f, .rgbBlurX = 0.6f,
    .rgbBlurY = 0.45f, .knee = 0.8f, .finalBlur = 0.0f, .bright = 1.3f, .maskType = 0.0f, .slotHeight = 1.5f,
    .slotGap = 0.22f, .slotEdge = 0.35f, .slotMelt = 0.65f, .slotLock = 1.0f, .slotLines = 2.0f, .slotShape = 1.0f,
    .slotAdjust = 1.0f, .slotDepth = 0.6f, .curvature = 0.0f, .corner = 0.03f, .vignette = 0.25f,
    .intensity = 1.0f};

// presets/4K/4k-base.slangp and 4k-ps1.slangp.
void apply4kPreset(CrtParameters &p) {
    p.softAll = 0.2f;
    p.lumaBlur = 0.5f;
    p.lumaTail = 0.4f;
    p.peaking = 0.1f;
    p.chromaTail = 1.15f;
    p.verticalBlur = 0.3f;
    p.maskPitch = 4.5f;
    p.meltBright = 0.5f;
    p.converge = 0.4f;
    p.finalBlur = 0.5f;
    p.bright = 1.0f;
}

// presets/Ally/ally-base.slangp and ally-ps1.slangp: 1080p.
void applyAllyPreset(CrtParameters &p) {
    p.lumaBlur = 0.4f;
    p.lumaTail = 0.6f;
    p.chromaBlur = 0.8f;
    p.curveLow = 0.3f;
    p.curveHigh = 0.65f;
    p.verticalBlur = 0.25f;
    p.maskPitch = 4.5f;
    p.finalBlur = 0.3f;
    p.bright = 1.0f;
}

// The README's suggested tube curvature per setting.
constexpr float curvatures[] = {0.0f, 0.05f, 0.15f, 0.3f};

// Per pass uniforms (crt.hlsli CrtPass).
struct PassUniforms {
    float sourceSize[4];
    float outputSize[4];
    float otherSize[4];
    float nativeSize[4];
    s32 origin[4];
    float blurTaps[2][maxBlurTaps / 2][4];  ///< horizontal, vertical: (weight, offset) twice
    float blurNorm[2];
    u32 blurCount[2];
    u32 boxScale;
    float gamma;
};

void setSize(float (&size)[4], u32 width, u32 height) {
    size[0] = static_cast<float>(width);
    size[1] = static_cast<float>(height);
    size[2] = 1.0f / size[0];
    size[3] = 1.0f / size[1];
}

// RGB triad pitch in screen pixels (crt.hlsli getTriadPitch).
float getTriadPitch(const CrtParameters &p, u32 outputHeight) {
    if (p.maskPitch >= 0.5f)
        return p.maskPitch;
    return std::max(3.0f, std::floor(static_cast<float>(outputHeight) / 2160.0f * 6.0f * p.maskSize + 0.5f));
}

// The post blur's gaussian taps on one axis (0 horizontal, 1 vertical), texels merged in pairs for linear filtering
// (the slang post passes' vertex shader). Texels under minBlurWeight of the centre are left out. With an odd radius
// the centre texel is split between the two sides (3 texels in 2 taps), else it takes its own tap.
void setBlurTaps(PassUniforms &uniforms, u32 axis, float blur, const CrtParameters &p, u32 outputHeight) {
    const float pitch = getTriadPitch(p, outputHeight);
    const float s0 = blur * pitch / 6.0f, sf = p.finalBlur * pitch / 6.0f;
    const float s = std::sqrt(s0 * s0 + sf * sf);
    const auto getWeight = [s](u32 j) { return std::exp(-0.5f * static_cast<float>(j * j) / (s * s)); };
    u32 radius = 0;
    if (s > 0.05f) {
        radius = std::min(static_cast<u32>(std::ceil(3.0f * s)), maxBlurRadius);
        while (radius > 0 && getWeight(radius) < minBlurWeight)
            radius--;
    }
    float sum = 0.0f;
    u32 count = 0;
    const auto addTap = [&](float weight, float offset) {
        uniforms.blurTaps[axis][count / 2][count % 2 * 2] = weight;
        uniforms.blurTaps[axis][count / 2][count % 2 * 2 + 1] = offset;
        sum += weight;
        count++;
    };
    const bool split = radius % 2 == 1;
    if (!split)
        addTap(1.0f, 0.0f);
    for (u32 j = split ? 0 : 1; j <= radius; j += 2) {
        const float a = j == 0 ? 0.5f : getWeight(j);
        const float b = j + 1 <= radius ? getWeight(j + 1) : 0.0f;
        const float offset = static_cast<float>(j) + b / (a + b);
        addTap(a + b, offset);
        addTap(a + b, -offset);
    }
    uniforms.blurNorm[axis] = 1.0f / sum;
    uniforms.blurCount[axis] = count;
}

void resizeImage(SDL_GPUDevice *device, CrtFilter::Image &image, SDL_GPUTextureFormat format, u32 width, u32 height) {
    if (image.texture && image.width == width && image.height == height)
        return;
    if (image.texture)
        SDL_ReleaseGPUTexture(device, image.texture);
    image = {createTexture(device, format, width, height), width, height};
}

void releaseImage(SDL_GPUDevice *device, CrtFilter::Image &image) {
    if (image.texture)
        SDL_ReleaseGPUTexture(device, image.texture);
    image = {};
}

SDL_GPUSampler *createSampler(SDL_GPUDevice *device, SDL_GPUFilter filter) {
    SDL_GPUSamplerCreateInfo info{};
    info.min_filter = filter;
    info.mag_filter = filter;
    info.mipmap_mode = SDL_GPU_SAMPLERMIPMAPMODE_NEAREST;
    info.address_mode_u = info.address_mode_v = info.address_mode_w = SDL_GPU_SAMPLERADDRESSMODE_CLAMP_TO_EDGE;
    SDL_GPUSampler *sampler = SDL_CreateGPUSampler(device, &info);
    if (!sampler)
        failGpu("SDL_CreateGPUSampler");
    return sampler;
}

SDL_GPUGraphicsPipeline *getPipeline(CrtFilter &filter, CrtPass pass, SDL_GPUTextureFormat format) {
    for (const CrtFilter::Pipeline &entry : filter.pipelines)
        if (entry.pass == pass && entry.format == format)
            return entry.pipeline;
    SDL_GPUDevice *device = filter.gpu.device;
    const PassShader &shader = passShaders[static_cast<size_t>(pass)];
    SDL_GPUShader *vertex = createShader(device, {vertexSpirv, vertexDxil}, SDL_GPU_SHADERSTAGE_VERTEX, 0, 0);
    SDL_GPUShader *fragment = createShader(device, shader.code, SDL_GPU_SHADERSTAGE_FRAGMENT, shader.samplers, 2);
    SDL_GPUGraphicsPipeline *pipeline =
        createScreenPipeline(device, vertex, fragment, format, pass == CrtPass::postKept ? 2 : 1);
    SDL_ReleaseGPUShader(device, vertex);
    SDL_ReleaseGPUShader(device, fragment);
    filter.pipelines.push_back({pass, format, pipeline});
    return pipeline;
}

// One pass: a triangle over `output` reading `inputs`.
struct PassDraw {
    CrtPass pass;
    SDL_GPUTexture *output;
    SDL_GPUTextureFormat format;
    std::array<SDL_GPUTextureSamplerBinding, 2> inputs;
    const PassUniforms &uniforms;
    const SDL_Rect *viewport = nullptr;  ///< the last pass: clears the target and draws only here
    SDL_GPUTexture *kept = nullptr;      ///< postKept's second target
};

void drawPass(CrtFilter &filter, SDL_GPUCommandBuffer *commands, const PassDraw &draw) {
    SDL_GPUColorTargetInfo colors[2]{};
    for (SDL_GPUColorTargetInfo &color : colors) {
        color.clear_color = {0.0f, 0.0f, 0.0f, 1.0f};
        color.load_op = draw.viewport ? SDL_GPU_LOADOP_CLEAR : SDL_GPU_LOADOP_DONT_CARE;
        color.store_op = SDL_GPU_STOREOP_STORE;
    }
    colors[0].texture = draw.output;
    colors[1].texture = draw.kept;
    SDL_GPURenderPass *pass = SDL_BeginGPURenderPass(commands, colors, draw.kept ? 2 : 1, nullptr);
    if (!pass)
        failGpu("SDL_BeginGPURenderPass");
    SDL_BindGPUGraphicsPipeline(pass, getPipeline(filter, draw.pass, draw.format));
    if (draw.viewport) {
        const SDL_Rect &area = *draw.viewport;
        const SDL_GPUViewport viewport{static_cast<float>(area.x), static_cast<float>(area.y),
            static_cast<float>(area.w), static_cast<float>(area.h), 0.0f, 1.0f};
        SDL_SetGPUViewport(pass, &viewport);
        SDL_SetGPUScissor(pass, &area);
    }
    SDL_BindGPUFragmentSamplers(pass, 0, draw.inputs.data(), passShaders[static_cast<size_t>(draw.pass)].samplers);
    SDL_PushGPUFragmentUniformData(commands, 1, &draw.uniforms, sizeof draw.uniforms);
    SDL_DrawGPUPrimitives(pass, 3, 1, 0, 0);
    SDL_EndGPURenderPass(pass);
    GpuCounts &counts = filter.gpu.counts;
    counts.addDraw(GpuUse::crt);
    GpuCounts::add(counts.renderPasses);
    GpuCounts::add(counts.pipelineBinds);
    GpuCounts::add(counts.textureBinds, passShaders[static_cast<size_t>(draw.pass)].samplers);
}
}

CrtParameters getCrtParameters(const DisplaySettings &display, u32 pictureHeight) {
    CrtParameters p = baseParameters;
    if (pictureHeight >= fourKMinHeight)
        apply4kPreset(p);
    else
        applyAllyPreset(p);
    // The slot presets (4k-ps1-slot, ally-ps1-slot): a finer pitch so the slots do not look harsh.
    if (display.crtMask == CrtMask::slot) {
        p.maskType = 1.0f;
        p.maskPitch = 3.0f;
    }
    p.curvature = curvatures[static_cast<size_t>(display.crtCurvature)];
    p.intensity = static_cast<float>(display.crtIntensity) / 100.0f;
    return p;
}

CrtFilter::CrtFilter(Gpu &gpu) : gpu(gpu) {}

CrtFilter::~CrtFilter() { releaseObjects(); }

void CrtFilter::releaseObjects() {
    for (const Pipeline &entry : pipelines)
        SDL_ReleaseGPUGraphicsPipeline(gpu.device, entry.pipeline);
    pipelines.clear();
    for (Image *image : {&native8[0], &native8[1], &native8[2], &native16[0], &native16[1], &native16[2], &boxRows,
             &weights, &view[0], &view[1]})
        releaseImage(gpu.device, *image);
    for (SDL_GPUSampler **sampler : {&nearest, &linear}) {
        if (*sampler)
            SDL_ReleaseGPUSampler(gpu.device, *sampler);
        *sampler = nullptr;
    }
}

void CrtFilter::draw(SDL_GPUCommandBuffer *commands, const Screen &screen, const PresentTarget &target,
    const SDL_Rect &area, const SDL_Rect &crop, const DisplaySettings &display, float gamma, SDL_GPUTexture *kept) {
    SDL_GPUDevice *device = gpu.device;
    if (!nearest) {
        nearest = createSampler(device, SDL_GPU_FILTER_NEAREST);
        linear = createSampler(device, SDL_GPU_FILTER_LINEAR);
    }
    const u32 scale = screen.height / screenHeight;
    const u32 width = static_cast<u32>(crop.w) / scale, height = static_cast<u32>(crop.h) / scale;
    const u32 areaWidth = static_cast<u32>(area.w), areaHeight = static_cast<u32>(area.h);
    for (Image &image : native8)
        resizeImage(device, image, unormFormat, width, height);
    for (Image &image : native16)
        resizeImage(device, image, floatFormat, width, height);
    resizeImage(device, weights, floatFormat, weightCount, 1);
    for (Image &image : view)
        resizeImage(device, image, floatFormat, areaWidth, areaHeight);

    const CrtParameters parameters = getCrtParameters(display, areaHeight);
    SDL_PushGPUFragmentUniformData(commands, 0, &parameters, sizeof parameters);
    PassUniforms native{};
    setSize(native.sourceSize, width, height);
    setSize(native.outputSize, width, height);
    setSize(native.nativeSize, width, height);
    native.gamma = 1.0f;
    auto bind = [](const Image &image, SDL_GPUSampler *sampler) {
        return SDL_GPUTextureSamplerBinding{image.texture, sampler};
    };
    const SDL_GPUTextureSamplerBinding none{};

    PassUniforms box = native;
    box.origin[2] = crop.x;
    box.origin[3] = crop.y;
    box.boxScale = scale;
    box.gamma = gamma;
    SDL_GPUTextureSamplerBinding boxSource{screen.texture, nearest};
    // Rows first, then columns: 2 * scale loads per PS1 pixel instead of scale * scale.
    if (scale > 1) {
        resizeImage(device, boxRows, sumFormat, width, static_cast<u32>(crop.h));
        drawPass(*this, commands, {CrtPass::boxRows, boxRows.texture, sumFormat, {boxSource, none}, box});
        boxSource = bind(boxRows, nearest);
    }
    drawPass(*this, commands, {CrtPass::box, native8[0].texture, unormFormat, {boxSource, none}, box});
    u32 picture = 0;
    if (parameters.softAll >= minSoftAll) {
        drawPass(*this, commands, {CrtPass::soft, native8[1].texture, unormFormat, {bind(native8[0], nearest), none},
            native});
        picture = 1;
    }
    PassUniforms kern = native;
    setSize(kern.outputSize, weightCount, 1);
    drawPass(*this, commands, {CrtPass::kern, weights.texture, floatFormat, {bind(native8[picture], nearest), none},
        kern});
    PassUniforms signal = native;
    setSize(signal.otherSize, weightCount, 1);
    drawPass(*this, commands, {CrtPass::signal, native8[2].texture, unormFormat,
        {bind(native8[picture], nearest), bind(weights, nearest)}, signal});
    drawPass(*this, commands, {CrtPass::verticalBlur, native16[0].texture, floatFormat,
        {bind(native8[2], nearest), none}, native});
    drawPass(*this, commands, {CrtPass::glowH, native16[1].texture, floatFormat, {bind(native16[0], nearest), none},
        native});
    drawPass(*this, commands, {CrtPass::glowV, native16[2].texture, floatFormat, {bind(native16[1], linear), none},
        native});

    PassUniforms beam = native;
    setSize(beam.sourceSize, width, height);
    setSize(beam.outputSize, areaWidth, areaHeight);
    setSize(beam.otherSize, width, height);
    drawPass(*this, commands, {CrtPass::beam, view[0].texture, floatFormat,
        {bind(native16[2], linear), bind(native16[0], linear)}, beam});
    PassUniforms rgb = beam;
    setSize(rgb.sourceSize, areaWidth, areaHeight);
    drawPass(*this, commands, {CrtPass::rgb, view[1].texture, floatFormat, {bind(view[0], linear), none}, rgb});
    PassUniforms post = rgb;
    setBlurTaps(post, 0, parameters.rgbBlurX, parameters, areaHeight);
    setBlurTaps(post, 1, parameters.rgbBlurY, parameters, areaHeight);
    post.origin[0] = area.x;
    post.origin[1] = area.y;
    drawPass(*this, commands, {kept ? CrtPass::postKept : CrtPass::post, target.texture, target.format,
        {bind(view[1], linear), bind(native8[0], nearest)}, post, &area, kept});
}
}
