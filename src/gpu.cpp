#include "crash.h"
#include "log.h"
#include "requirements.h"
#include "gpu.h"
#include "game.h"
#include "native_cpp.h"
#include "runtime.h"
#include "stall.h"
#include "version.h"
#include <SDL3/SDL.h>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>
#include <utility>
#ifdef __linux__
#include <dlfcn.h>
#endif

#if __has_feature(thread_sanitizer)
// libdbus, which SDL_Init and SDL_Quit may load, takes its own mutexes in both orders.
extern "C" const char *__tsan_default_suppressions() { return "deadlock:libdbus-1.so\n"; }
#endif

#ifdef _WIN32
// Optimus and PowerXpress laptops run a program on the discrete GPU when it exports these.
extern "C" SMT_EXPORT smt::u32 NvOptimusEnablement = 1;
extern "C" SMT_EXPORT smt::s32 AmdPowerXpressRequestHighPerformance = 1;
#endif

namespace smt {
namespace {
#ifdef NDEBUG
constexpr bool gpuDebug = false;
#else
constexpr bool gpuDebug = true;
#endif
constexpr const char *offscreenDriver = "offscreen";
constexpr SDL_GPUShaderFormat shaderFormats = SDL_GPU_SHADERFORMAT_SPIRV | SDL_GPU_SHADERFORMAT_DXIL |
    SDL_GPU_SHADERFORMAT_MSL;
// Between attempts to create a device after a loss, while the driver resets.
constexpr std::chrono::milliseconds createRetryDelay{500};

// SDL ranks a discrete GPU first (Vulkan by device type, D3D12 by DXGI's high performance order) unless asked for
// low power.
SDL_GPUDevice *createDevice() {
#ifdef __linux__
    // WSL's D3D12 runtime registers a thread-key destructor on each thread that uses it; unloading it with a
    // destroyed device leaves that destructor pointing at unmapped code, so it stays loaded.
    static const bool pinned = dlopen("libd3d12core.so", RTLD_LAZY | RTLD_NODELETE) != nullptr;
    (void)pinned;
#endif
    return SDL_CreateGPUDevice(shaderFormats, gpuDebug, nullptr);
}

// Claims every window for `device`; on a failure releases the ones claimed and keeps SDL's error.
bool claimWindows(SDL_GPUDevice *device, std::span<SDL_Window *const> windows) {
    for (std::size_t i = 0; i < windows.size(); ++i)
        if (!SDL_ClaimWindowForGPUDevice(device, windows[i])) {
            const std::string error = SDL_GetError();
            for (std::size_t j = 0; j < i; ++j)
                SDL_ReleaseWindowFromGPUDevice(device, windows[j]);
            SDL_SetError("SDL_ClaimWindowForGPUDevice: %s", error.c_str());
            return false;
        }
    return true;
}
}

void failSdl(const char *call) {
    logError("%s: %s", call, SDL_GetError());
    std::abort();
}

void failGpu(const char *call) { throw GpuLost{std::string(call) + ": " + SDL_GetError()}; }

GpuCountValues GpuCounts::read() const {
    GpuCountValues values;
    for (std::size_t i = 0; i < draws.size(); ++i)
        values.draws[i] = draws[i].load(std::memory_order_relaxed);
    values.pipelineBinds = pipelineBinds.load(std::memory_order_relaxed);
    values.textureBinds = textureBinds.load(std::memory_order_relaxed);
    values.uploads = uploads.load(std::memory_order_relaxed);
    values.uploadBytes = uploadBytes.load(std::memory_order_relaxed);
    values.copies = copies.load(std::memory_order_relaxed);
    values.renderPasses = renderPasses.load(std::memory_order_relaxed);
    values.submits = submits.load(std::memory_order_relaxed);
    return values;
}

void writeGpuLog(std::FILE *file, const char *label, const GpuCountValues &now, GpuCountValues &last) {
    std::fputs(label, file);
    for (std::size_t i = 0; i < now.draws.size(); ++i)
        std::fprintf(file, " %llu", static_cast<unsigned long long>(now.draws[i] - last.draws[i]));
    for (const u64 GpuCountValues::*field : {&GpuCountValues::pipelineBinds, &GpuCountValues::textureBinds,
             &GpuCountValues::uploads, &GpuCountValues::uploadBytes, &GpuCountValues::copies,
             &GpuCountValues::renderPasses, &GpuCountValues::submits})
        std::fprintf(file, " %llu", static_cast<unsigned long long>(now.*field - last.*field));
    std::fputc('\n', file);
    last = now;
}

Gpu::Gpu(GpuMode mode) : mode(mode) {
    if (mode == GpuMode::none) {
        logInfo("gpu: none");
        return;
    }
    if (mode == GpuMode::offscreen)
        SDL_SetHint(SDL_HINT_VIDEO_DRIVER, offscreenDriver);
    // The identifier is the Wayland app id and matches kichijoji.desktop; the name shows in audio mixers.
    SDL_SetAppMetadata(appName, smtVersion, appId);
    if (!SDL_Init(SDL_INIT_VIDEO))
        failStartup(std::string("SDL_Init failed: ") + SDL_GetError() + "\nNo display could be opened.");
    device = createDevice();
    if (const std::string problem = checkGpuSupport(getGpuSupport(device)); !problem.empty())
        failStartup(problem);
    const SDL_PropertiesID properties = SDL_GetGPUDeviceProperties(device);
    logInfo("gpu: %s, %s, driver %s %s", SDL_GetGPUDeviceDriver(device),
        SDL_GetStringProperty(properties, SDL_PROP_GPU_DEVICE_NAME_STRING, "unknown device"),
        SDL_GetStringProperty(properties, SDL_PROP_GPU_DEVICE_DRIVER_NAME_STRING, "unknown"),
        SDL_GetStringProperty(properties, SDL_PROP_GPU_DEVICE_DRIVER_VERSION_STRING, ""));
}

Gpu::~Gpu() {
    if (device)
        SDL_DestroyGPUDevice(device);
    if (mode == GpuMode::none)
        return;
    // A dialog's device ends while the game window's runs on, so only the last user of SDL quits it.
    SDL_QuitSubSystem(SDL_INIT_VIDEO);
    if (SDL_WasInit(0) == 0)
        SDL_Quit();
}

void Gpu::addUser(const GpuUser &user) {
    std::unique_lock hold(deviceMutex);
    users.push_back(user);
}

void Gpu::removeUser(void *context) {
    std::unique_lock hold(deviceMutex);
    std::erase_if(users, [&](const GpuUser &user) { return user.context == context; });
}

void Gpu::claimWindow(SDL_Window *window) {
    if (!SDL_ClaimWindowForGPUDevice(device, window))
        failSdl("SDL_ClaimWindowForGPUDevice");
    windows.push_back(window);
}

void Gpu::releaseWindow(SDL_Window *window) {
    SDL_ReleaseWindowFromGPUDevice(device, window);
    std::erase(windows, window);
}

void Gpu::setLost(const GpuLost &error) {
    if (lost.exchange(true))
        return;
    logWarning("gpu: %s", error.message.c_str());
    std::unique_lock hold(lostMutex);
    lostReason = error;
}

void Gpu::loseDevice() { setLost({"device lost by request", false}); }

void Gpu::recreate() {
    std::unique_lock hold(deviceMutex);
    if (!lost)
        return;
    const auto start = std::chrono::steady_clock::now();
    GpuLost reason;
    {
        std::unique_lock message(lostMutex);
        reason = lostReason;
    }
    // Each loss and each failed attempt to create the device counts; repeated ones end the game with the reason.
    const auto count = [&](const std::string &failure) {
        const auto now = std::chrono::steady_clock::now();
        std::erase_if(losses, [&](auto time) { return now - time > lossWindow; });
        losses.push_back(now);
        if (losses.size() < maxLosses)
            return;
        logError("The graphics device stopped %u times within %lld seconds (%s). Update the graphics driver; if it "
                 "still happens, lower the internal resolution.",
            maxLosses, static_cast<long long>(lossWindow.count()), failure.c_str());
        std::abort();
    };
    if (reason.counted)
        count(reason.message);
    for (auto user = users.rbegin(); user != users.rend(); ++user)
        user->release(user->context);
    for (SDL_Window *window : windows)
        SDL_ReleaseWindowFromGPUDevice(device, window);
    SDL_DestroyGPUDevice(device);
    device = nullptr;
    for (;;) {
        device = createDevice();
        if (device && claimWindows(device, windows))
            break;
        const std::string failure = SDL_GetError();
        if (device)
            SDL_DestroyGPUDevice(device);
        device = nullptr;
        logWarning("%s: %s", __func__, failure.c_str());
        count(failure);
        std::this_thread::sleep_for(createRetryDelay);
    }
    for (const GpuUser &user : users)
        if (user.restore)
            user.restore(user.context);
    lost = false;
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    logWarning("gpu: device lost (%s), made again in %.0f ms", reason.message.c_str(), ms);
}

SDL_GPUShader *createShader(SDL_GPUDevice *device, ShaderCode code, SDL_GPUShaderStage stage, u32 samplers,
    u32 uniforms) {
    const bool dxil = SDL_GetGPUShaderFormats(device) & SDL_GPU_SHADERFORMAT_DXIL;
    const std::span<const u8> bytes = dxil ? code.dxil : code.spirv;
    SDL_GPUShaderCreateInfo info{};
    info.code_size = bytes.size();
    info.code = bytes.data();
    info.entrypoint = "main";
    info.format = dxil ? SDL_GPU_SHADERFORMAT_DXIL : SDL_GPU_SHADERFORMAT_SPIRV;
    info.stage = stage;
    info.num_samplers = samplers;
    info.num_uniform_buffers = uniforms;
    SDL_GPUShader *shader = SDL_CreateGPUShader(device, &info);
    if (!shader)
        failGpu("SDL_CreateGPUShader");
    return shader;
}

SDL_GPUTexture *createTexture(SDL_GPUDevice *device, SDL_GPUTextureFormat format, u32 width, u32 height) {
    SDL_GPUTextureCreateInfo info{};
    info.type = SDL_GPU_TEXTURETYPE_2D;
    info.format = format;
    info.usage = SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET;
    info.width = width;
    info.height = height;
    info.layer_count_or_depth = 1;
    info.num_levels = 1;
    SDL_GPUTexture *texture = SDL_CreateGPUTexture(device, &info);
    if (!texture)
        failGpu("SDL_CreateGPUTexture");
    return texture;
}

SDL_GPUTransferBuffer *createTransferBuffer(SDL_GPUDevice *device, SDL_GPUTransferBufferUsage usage, u32 size) {
    SDL_GPUTransferBufferCreateInfo info{};
    info.usage = usage;
    info.size = size;
    SDL_GPUTransferBuffer *buffer = SDL_CreateGPUTransferBuffer(device, &info);
    if (!buffer)
        failGpu("SDL_CreateGPUTransferBuffer");
    return buffer;
}

SDL_GPUGraphicsPipeline *createScreenPipeline(SDL_GPUDevice *device, SDL_GPUShader *vertex, SDL_GPUShader *fragment,
    SDL_GPUTextureFormat format, u32 targets) {
    std::vector<SDL_GPUColorTargetDescription> colors(targets);
    for (SDL_GPUColorTargetDescription &color : colors)
        color.format = format;
    SDL_GPUGraphicsPipelineCreateInfo info{};
    info.vertex_shader = vertex;
    info.fragment_shader = fragment;
    info.primitive_type = SDL_GPU_PRIMITIVETYPE_TRIANGLELIST;
    info.rasterizer_state.fill_mode = SDL_GPU_FILLMODE_FILL;
    info.rasterizer_state.cull_mode = SDL_GPU_CULLMODE_NONE;
    info.target_info.color_target_descriptions = colors.data();
    info.target_info.num_color_targets = targets;
    SDL_GPUGraphicsPipeline *pipeline = SDL_CreateGPUGraphicsPipeline(device, &info);
    if (!pipeline)
        failGpu("SDL_CreateGPUGraphicsPipeline");
    return pipeline;
}

std::vector<u32> readTexture(SDL_GPUDevice *device, SDL_GPUTexture *texture, u32 width, u32 height) {
    const StallTimer timer(StallKind::readback);
    const u32 bytes = width * height * sizeof(u32);
    SDL_GPUTransferBuffer *buffer = createTransferBuffer(device, SDL_GPU_TRANSFERBUFFERUSAGE_DOWNLOAD, bytes);
    SDL_GPUCommandBuffer *commands = SDL_AcquireGPUCommandBuffer(device);
    if (!commands)
        failGpu("SDL_AcquireGPUCommandBuffer");
    SDL_GPUCopyPass *pass = SDL_BeginGPUCopyPass(commands);
    SDL_GPUTextureRegion source{};
    source.texture = texture;
    source.w = width;
    source.h = height;
    source.d = 1;
    SDL_GPUTextureTransferInfo destination{};
    destination.transfer_buffer = buffer;
    SDL_DownloadFromGPUTexture(pass, &source, &destination);
    SDL_EndGPUCopyPass(pass);
    SDL_GPUFence *fence = SDL_SubmitGPUCommandBufferAndAcquireFence(commands);
    if (!fence || !SDL_WaitForGPUFences(device, true, &fence, 1))
        failGpu("SDL_WaitForGPUFences");
    SDL_ReleaseGPUFence(device, fence);
    std::vector<u32> pixels(width * height);
    const void *mapped = SDL_MapGPUTransferBuffer(device, buffer, false);
    if (!mapped)
        failGpu("SDL_MapGPUTransferBuffer");
    std::memcpy(pixels.data(), mapped, bytes);
    SDL_UnmapGPUTransferBuffer(device, buffer);
    SDL_ReleaseGPUTransferBuffer(device, buffer);
    return pixels;
}

void writePng(const std::string &path, std::span<const u32> pixels, u32 width, u32 height) {
    SDL_Surface *surface = SDL_CreateSurfaceFrom(static_cast<int>(width), static_cast<int>(height),
        SDL_PIXELFORMAT_RGBA32, const_cast<u32 *>(pixels.data()), static_cast<int>(width * sizeof(u32)));
    if (!surface || !SDL_SavePNG(surface, path.c_str())) {
        logError("%s: can't write %s: %s", __func__, path.c_str(), SDL_GetError());
        std::abort();
    }
    SDL_DestroySurface(surface);
}
}

// Natives of libgpu: replace.tsv rows "renderer". The environments live in libgpu's own variables in game memory, as
// PsyQ keeps them; the drawing and image calls go to the renderer.
using namespace smt;

namespace {
// libgpu's variables (PS1 addresses).
constexpr u32 gpuEnvAddress = 0x800B5964;          // _gpu_env: the GPU version byte, then the rest of the state
constexpr u32 gpuEnvQueueModeAddress = 0x800B5965;
constexpr u32 gpuEnvWidthAddress = 0x800B5968;     // _gpu_env_w: VRAM width the DR_ENV clip words clamp to
constexpr u32 gpuEnvHeightAddress = 0x800B596A;
constexpr u32 drawEnvTableAddress = 0x800B5974;    // DrawOTagEnv_tbl: the DRAWENV put last
constexpr u32 dispEnvTableAddress = 0x800B59D0;    // _gpu_env_dispenv: the DISPENV put last
constexpr u32 gpuEnvSize = 0x80;
constexpr u32 drawEnvSize = 0x5C;
constexpr u32 dispEnvSize = 0x14;
constexpr u32 drawEnvPacket = 0x1C;  // DRAWENV.dr_env
constexpr u32 dispEnvRgb24 = 0x11;   // DISPENV.isrgb24
constexpr u8 gpuVersion = 1;

// A libgpu RECT.
struct Rect {
    s16 x, y, w, h;
};

struct LibGpu {
    u32 videoMode = 0;
    u32 drawSyncCallback = 0;
};
LibGpu libGpu;

Renderer &renderer() { return getRuntime().renderer; }

// The host addresses of libgpu's variables.
struct Variables {
    GameAddr gpuEnv = findGameAddress(gpuEnvAddress);
    GameAddr queueMode = findGameAddress(gpuEnvQueueModeAddress);
    GameAddr width = findGameAddress(gpuEnvWidthAddress);
    GameAddr height = findGameAddress(gpuEnvHeightAddress);
    GameAddr drawEnv = findGameAddress(drawEnvTableAddress);
    GameAddr dispEnv = findGameAddress(dispEnvTableAddress);
};

const Variables &getVariables() {
    static const Variables variables;
    return variables;
}

VramRect getRect(GameAddr address) {
    const auto &rect = at<Rect>(address);
    return {rect.x, rect.y, rect.w, rect.h};
}

// Fills DRAWENV.dr_env with the translated SetDrawEnv2, links it to `link`, draws it and keeps the DRAWENV.
void putDrawEnv(GameAddr env, u32 link) {
    static u32 words[4];
    const GameAddr packet = env + drawEnvPacket;
    words[0] = packet;
    words[1] = env;
    static const GameEntry setDrawEnv2 = findGameEntry("SetDrawEnv2");
    setDrawEnv2(words);
    u32 &tag = at<u32>(packet);
    tag = (tag & ~linkMask) | (link & linkMask);
    renderer().drawOTag(packet);
    std::memcpy(getBytes(getVariables().drawEnv), getBytes(env), drawEnvSize);
}
}

extern "C" s32 ResetGraph(s32 p0) {
    const u32 mode = static_cast<u32>(p0) & 7;
    if (mode != 0 && mode != 3 && mode != 5)
        return 0;
    std::memset(getBytes(getVariables().gpuEnv), 0, gpuEnvSize);
    at<u8>(getVariables().gpuEnv) = gpuVersion;
    at<u8>(getVariables().queueMode) = 1;
    at<u16>(getVariables().width) = vramWidth;
    at<u16>(getVariables().height) = vramHeight;
    std::memset(getBytes(getVariables().drawEnv), 0xFF, drawEnvSize);
    std::memset(getBytes(getVariables().dispEnv), 0xFF, dispEnvSize);
    return gpuVersion;
}

extern "C" s32 SetVideoMode(s32 p0) {
    return static_cast<s32>(std::exchange(libGpu.videoMode, static_cast<u32>(p0)));
}

extern "C" s32 GetVideoMode(void) { return static_cast<s32>(libGpu.videoMode); }

extern "C" void SetDispMask(s32 p0) {
    if (!p0)
        std::memset(getBytes(getVariables().dispEnv), 0xFF, dispEnvSize);
    DisplayState state = renderer().displayState;
    state.enabled = p0 != 0;
    renderer().setDisplay(state);
}

extern "C" u32 PutDispEnv(u32 p0) {
    std::memcpy(getBytes(getVariables().dispEnv), getBytes(p0), dispEnvSize);
    DisplayState state = renderer().displayState;
    state.rect = getRect(p0);
    state.rgb24 = at<u8>(p0 + dispEnvRgb24) != 0;
    renderer().setDisplay(state);
    return p0;
}

extern "C" u32 PutDrawEnv(u32 p0) {
    putDrawEnv(p0, linkMask);
    return p0;
}

extern "C" void DrawOTagEnv(u32 p0, u32 p1) { putDrawEnv(p1, p0); }

extern "C" u32 GetDispEnv(u32 p0) {
    std::memcpy(getBytes(p0), getBytes(getVariables().dispEnv), dispEnvSize);
    return p0;
}

extern "C" u32 GetDrawEnv(u32 p0) {
    std::memcpy(getBytes(p0), getBytes(getVariables().drawEnv), drawEnvSize);
    return p0;
}

extern "C" void DrawOTag(u32 p0) { renderer().drawOTag(p0); }

extern "C" void smtLoseGpuDevice(void) { getRuntime().gpu.loseDevice(); }

// The 2D map's wide view (patch.c m2dDrawMap).
extern "C" s32 smtGetWideMargin(void) { return renderer().getWideMargin(); }
extern "C" void smtAddWideRange(u32 start, u32 size) { renderer().addWideRange(start, size); }
extern "C" void smtAddWidePanel(u32 start, u32 size) { renderer().addWidePanel(start, size); }
extern "C" void smtAddWideSpreadRange(u32 start, u32 size) { renderer().addWideSpreadRange(start, size); }
extern "C" void smtAddWideFrameRange(u32 start, u32 size, s32 inset) {
    renderer().addWideFrameRange(start, size, inset);
}
extern "C" void smtAddWideDraws(u32 anchor, const u32 *words, u32 count) {
    renderer().addWideDraws(anchor, {words, count});
}

extern "C" s32 DrawOTag2(u32 p0) {
    DrawOTag(p0);
    return 0;
}

extern "C" void DrawPrim(u32 p0) { renderer().drawPacket(p0); }

extern "C" s32 DrawSync(s32 p0) {
    (void)p0;
    renderer().drawSync();
    return 0;
}

extern "C" s32 DrawSyncCallback(s32 p0) {
    return static_cast<s32>(std::exchange(libGpu.drawSyncCallback, static_cast<u32>(p0)));
}

extern "C" s32 ClearImage(u32 p0, u8 p1, u8 p2, u8 p3) {
    renderer().clearImage(getRect(p0), p1 | static_cast<u32>(p2) << 8 | static_cast<u32>(p3) << 16);
    return 0;
}

extern "C" s32 LoadImage(u32 p0, u32 p1) {
    const VramRect rect = getRect(p0);
    if (rect.w <= 0 || rect.h <= 0)
        return 0;
    renderer().loadImage(rect,
        {reinterpret_cast<const u16 *>(getBytes(p1)), static_cast<std::size_t>(rect.w) * static_cast<std::size_t>(rect.h)});
    return 0;
}

extern "C" s32 MoveImage(u32 p0, s32 p1, s32 p2) {
    const VramRect rect = getRect(p0);
    if (!rect.w || !rect.h)
        return -1;
    renderer().moveImage(rect, p1, p2);
    return 0;
}

extern "C" s32 StoreImage(u32 p0, u32 p1) {
    const VramRect rect = getRect(p0);
    if (rect.w <= 0 || rect.h <= 0)
        return 0;
    renderer().storeImage(rect,
        {reinterpret_cast<u16 *>(getBytes(p1)), static_cast<std::size_t>(rect.w) * static_cast<std::size_t>(rect.h)});
    return 0;
}

// Links the table back to front: entry i points at entry i - 1, entry 0 ends the list.
extern "C" u32 ClearOTagR(u32 p0, s32 p1) {
    auto &table = at<u32>(p0);
    auto *entries = &table;
    for (u32 i = 1; i < static_cast<u32>(p1); ++i)
        entries[i] = getGameAddress(&entries[i - 1]) & linkMask;
    entries[0] = linkMask;
    return p0;
}

extern "C" u32 FntLoad(s32 p0, s32 p1) {
    (void)p0, (void)p1;
    return 0;
}

extern "C" s32 FntOpen(s32 p0, s32 p1, s32 p2, s32 p3, s32 p4, s32 p5) {
    (void)p0, (void)p1, (void)p2, (void)p3, (void)p4, (void)p5;
    return 0;
}

extern "C" u32 FntFlush(s32 p0) {
    (void)p0;
    return 0;
}

extern "C" s32 FntPrint(u32 p0, ...) {
    (void)p0;
    return 0;
}

extern "C" s32 GetGraphDebug(void) { return 0; }

extern "C" s32 SetGraphDebug(s8 p0) {
    (void)p0;
    return 0;
}

extern "C" s32 SetGraphQueue(s32 p0) {
    (void)p0;
    return 0;
}

extern "C" u32 GetODE(void) { return 0; }

extern "C" u32 SetDumpFnt(s32 p0) {
    (void)p0;
    return 0;
}

// libgs's OT insert for GsSortSprite and GsSortBoxFill: links `packet` (`words` words long) at entry z of the
// GsOT at `ot` (+4 the entries, +8 the z offset). @return the address after the packet
extern "C" s32 _make_packet(s32 packet, s32 ot, s32 z, s32 words) {
    const s32 index = static_cast<u16>(z) - at<s32>(static_cast<GameAddr>(ot) + 8);
    if (index < 0)
        logWarning("ps_sort_sprite,bg: z resolution overflow");
    const GameAddr entry = at<u32>(static_cast<GameAddr>(ot) + 4) + 4 * static_cast<u32>(index);
    at<u32>(static_cast<GameAddr>(packet)) = at<u32>(entry);
    at<u8>(static_cast<GameAddr>(packet) + 3) = static_cast<u8>(words);
    at<u32>(entry) = static_cast<u32>(packet) & linkMask;
    return packet + 4 * static_cast<u8>(words) + 4;
}

extern "C" s32 LoadImage2(u32 p0, u32 p1) { return LoadImage(p0, p1); }

extern "C" s32 MoveImage2(u32 p0, s32 p1, s32 p2) { return MoveImage(p0, p1, p2); }

extern "C" s32 ClearImage2(u32 p0, u8 p1, u8 p2, u8 p3) { return ClearImage(p0, p1, p2, p3); }

extern "C" s32 StoreImage2(u32 p0, u32 p1) { return StoreImage(p0, p1); }
