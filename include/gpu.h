#pragma once
#include "types.h"
#include <SDL3/SDL_gpu.h>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <shared_mutex>
#include <span>
#include <string>
#include <vector>

namespace smt {
/// Where SDL's video subsystem draws: a desktop window, nowhere (headless runs that write pictures), or no device at all
/// (headless runs without pictures: the renderer keeps only its CPU copy of VRAM).
enum class GpuMode : u8 { window, offscreen, none };

/// Thrown by failGpu: an SDL GPU call failed, which the port takes as a lost device (a driver reset or hang).
struct GpuLost {
    std::string message;
    bool counted = true;  ///< false for loseDevice, which does not count toward maxLosses
};

/// Something holding GPU objects. `release` frees them before a lost device is destroyed; they are made again on the
/// new device when next used, and `restore` (may be null) sets device state that is not an object.
struct GpuUser {
    void (*release)(void *context);
    void (*restore)(void *context);
    void *context;
};

/// What a counted draw is for: the game's draws into VRAM, the wide frame and the images between frames drawn again,
/// a screen texture from VRAM or a redraw target, a copy between scales, the window's picture and its CRT passes.
enum class GpuUse : u8 { vram, wide, inBetween, screen, resample, present, crt, count };

/// GpuCounts read at one time.
struct GpuCountValues {
    std::array<u64, static_cast<std::size_t>(GpuUse::count)> draws{};
    u64 pipelineBinds = 0, textureBinds = 0, uploads = 0, uploadBytes = 0, copies = 0, renderPasses = 0, submits = 0;
};

/// GPU commands recorded since the start, for --gpu-log and the exit log. The game and window threads add to them.
struct GpuCounts {
    std::array<std::atomic<u64>, static_cast<std::size_t>(GpuUse::count)> draws{};
    std::atomic<u64> pipelineBinds{0};
    std::atomic<u64> textureBinds{0};  ///< texture and sampler pairs bound
    std::atomic<u64> uploads{0};
    std::atomic<u64> uploadBytes{0};
    std::atomic<u64> copies{0};  ///< texture to texture copies and blits
    std::atomic<u64> renderPasses{0};
    std::atomic<u64> submits{0};  ///< renderer submits that ran on the GPU

    void addDraw(GpuUse use) { draws[static_cast<std::size_t>(use)].fetch_add(1, std::memory_order_relaxed); }
    static void add(std::atomic<u64> &count, u64 n = 1) { count.fetch_add(n, std::memory_order_relaxed); }
    GpuCountValues read() const;
};

/// Writes a --gpu-log line: `label`, then the counts since `last` (draws by GpuUse, pipeline binds, texture binds,
/// uploads, upload bytes, copies, render passes, submits), and sets `last` to `now`.
void writeGpuLog(std::FILE *file, const char *label, const GpuCountValues &now, GpuCountValues &last);

/// SDL video and the GPU device. Runtime owns it; the renderer draws with it, the window presents with it.
struct Gpu {
    /// Starts SDL video and creates the device, unless `mode` is none; aborts when either fails.
    explicit Gpu(GpuMode mode);
    ~Gpu();
    Gpu(const Gpu &) = delete;
    Gpu &operator=(const Gpu &) = delete;

    void addUser(const GpuUser &user);
    void removeUser(void *context);
    /// Claims `window` for the device, again after each recreate; aborts when SDL fails.
    void claimWindow(SDL_Window *window);
    void releaseWindow(SDL_Window *window);
    /// Marks the device lost after a failed call; the first loss of a device is logged.
    void setLost(const GpuLost &lost);
    /// Debug: marks the device lost as a failed call would, so the next recreate replaces it.
    void loseDevice();
    /// Replaces a lost device: releases the users' objects, destroys the device, creates it again and claims the
    /// windows. Takes deviceMutex, so the caller holds no lock of it. Aborts after maxLosses failed calls or failed
    /// creates within lossWindow.
    void recreate();

    static constexpr u32 maxLosses = 3;
    static constexpr std::chrono::seconds lossWindow{10};

    const GpuMode mode;
    SDL_GPUDevice *device = nullptr;  ///< null in GpuMode::none
    /// Held from a command buffer's first command to its submit. SDL's Vulkan backend moves textures to other memory at
    /// a submit, which breaks a command buffer another thread is recording with them.
    std::mutex commandMutex;
    /// Held shared by a thread using the device that does not recreate it (the game thread beside a window), and by
    /// recreate exclusively. Taken before commandMutex.
    std::shared_mutex deviceMutex;
    std::atomic<bool> lost{false};
    /// A window thread recreates a lost device; without one the thread that finds the loss does.
    std::atomic<bool> windowRecreates{false};
    std::mutex lostMutex;
    GpuLost lostReason;  ///< under lostMutex
    std::vector<GpuUser> users;
    std::vector<SDL_Window *> windows;
    std::vector<std::chrono::steady_clock::time_point> losses;  ///< recreates within lossWindow
    GpuCounts counts;
};

/// Prints the failing SDL call with SDL_GetError and aborts.
[[noreturn]] void failSdl(const char *call);
/// Throws GpuLost with the failing SDL GPU call and SDL_GetError.
[[noreturn]] void failGpu(const char *call);

/// One shader compiled for each backend.
struct ShaderCode {
    std::span<const u8> spirv;
    std::span<const u8> dxil;
};

// SDL GPU objects; each throws GpuLost when SDL fails.
SDL_GPUShader *createShader(SDL_GPUDevice *device, ShaderCode code, SDL_GPUShaderStage stage, u32 samplers,
    u32 uniforms);
/// A 2D texture to sample and draw into.
SDL_GPUTexture *createTexture(SDL_GPUDevice *device, SDL_GPUTextureFormat format, u32 width, u32 height);
SDL_GPUTransferBuffer *createTransferBuffer(SDL_GPUDevice *device, SDL_GPUTransferBufferUsage usage, u32 size);
/// A pipeline that draws one triangle over its targets (`targets` of one format), without vertex input or blending.
SDL_GPUGraphicsPipeline *createScreenPipeline(SDL_GPUDevice *device, SDL_GPUShader *vertex, SDL_GPUShader *fragment,
    SDL_GPUTextureFormat format, u32 targets = 1);
/// Downloads a 32-bit texture and waits for it. The caller holds Gpu::commandMutex when another thread may submit.
std::vector<u32> readTexture(SDL_GPUDevice *device, SDL_GPUTexture *texture, u32 width, u32 height);
/// Writes RGBA8 pixels to `path` as a PNG; aborts when it cannot.
void writePng(const std::string &path, std::span<const u32> pixels, u32 width, u32 height);
}
