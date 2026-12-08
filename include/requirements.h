#pragma once
#include "types.h"
#include <filesystem>
#include <string>

struct SDL_GPUDevice;

namespace smt {
enum class OsKind : u8 { windows, linux, other };

/// The running system: the Windows version, or on Linux the C library (glibc) version.
struct OsVersion {
    OsKind kind = OsKind::other;
    u32 major = 0;
    u32 minor = 0;
    u32 build = 0;
};

/// What the GPU device offers the renderer.
struct GpuSupport {
    bool hasDevice = false;
    std::string driver;         ///< SDL's GPU driver name: "vulkan", "direct3d12"
    std::string missingFormat;  ///< a texture format the renderer needs and the device lacks, empty when none
};

/// Windows 10, the first with Direct3D 12.
inline constexpr u32 minWindowsMajor = 10;
/// glibc of Ubuntu 22.04, the release build's baseline.
inline constexpr u32 minGlibcMajor = 2;
inline constexpr u32 minGlibcMinor = 35;

OsVersion getOsVersion();
/// @return a message for the player when the system is older than the release supports, empty when it is fine
std::string checkOsVersion(const OsVersion &version);

/// Reads the driver and the texture formats the renderer draws to and samples; `device` may be null.
GpuSupport getGpuSupport(SDL_GPUDevice *device);
/// @return a message for the player when the GPU can't run the renderer, empty when it can
std::string checkGpuSupport(const GpuSupport &support);

/// @return free bytes on the drive holding `folder` (or its nearest existing parent), or the u64 maximum when unknown
u64 getFreeSpace(const std::filesystem::path &folder);
/// @return a message for the player when `available` bytes can't hold `needed` in `folder`, empty when they can
std::string checkFreeSpace(const std::filesystem::path &folder, u64 available, u64 needed);
}
