#include "requirements.h"
#include "log.h"
#include <SDL3/SDL.h>
#include <array>
#include <charconv>
#include <cinttypes>
#include <cstdio>
#include <limits>
#include <string_view>
#ifdef _WIN32
#include <windows.h>
#elif defined(__GLIBC__)
#include <gnu/libc-version.h>
#endif

namespace smt {
namespace {
constexpr u64 megabyte = 1 << 20;

struct RendererFormat {
    SDL_GPUTextureFormat format;
    const char *name;
};
// The formats the renderer, the CRT filter and the UI make textures in, each sampled and drawn to.
constexpr std::array<RendererFormat, 4> rendererFormats{{
    {SDL_GPU_TEXTUREFORMAT_R8G8B8A8_UNORM, "R8G8B8A8_UNORM"},
    {SDL_GPU_TEXTUREFORMAT_B5G5R5A1_UNORM, "B5G5R5A1_UNORM"},
    {SDL_GPU_TEXTUREFORMAT_R16G16B16A16_FLOAT, "R16G16B16A16_FLOAT"},
    {SDL_GPU_TEXTUREFORMAT_R32G32B32A32_FLOAT, "R32G32B32A32_FLOAT"},
}};
constexpr std::array<std::string_view, 2> rendererDrivers{"vulkan", "direct3d12"};

#ifdef __GLIBC__
u32 readNumber(std::string_view &text) {
    u32 value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    text.remove_prefix(static_cast<size_t>(end - text.data()));
    if (!text.empty() && text.front() == '.')
        text.remove_prefix(1);
    return value;
}
#endif
}

OsVersion getOsVersion() {
    OsVersion version;
#ifdef _WIN32
    // GetVersionEx reports 6.2 to programs without a manifest; RtlGetVersion reports the real version.
    using RtlGetVersion = LONG(WINAPI *)(OSVERSIONINFOW *);
    OSVERSIONINFOW info{};
    info.dwOSVersionInfoSize = sizeof info;
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (const auto get = reinterpret_cast<RtlGetVersion>(reinterpret_cast<void *>(GetProcAddress(ntdll, "RtlGetVersion"))); get && get(&info) == 0)
            version = {OsKind::windows, info.dwMajorVersion, info.dwMinorVersion, info.dwBuildNumber};
#elif defined(__GLIBC__)
    std::string_view text = gnu_get_libc_version();
    version.kind = OsKind::linux;
    version.major = readNumber(text);
    version.minor = readNumber(text);
    version.build = readNumber(text);
#endif
    return version;
}

std::string checkOsVersion(const OsVersion &version) {
    if (version.kind == OsKind::windows && version.major < minWindowsMajor) {
        logError("%s: Windows %u.%u build %u, needs %u", __func__, version.major, version.minor, version.build, minWindowsMajor);
        return "This version of Windows is too old for the game. It needs Windows 10 or 11, 64-bit.";
    }
    if (version.kind == OsKind::linux
        && (version.major < minGlibcMajor || (version.major == minGlibcMajor && version.minor < minGlibcMinor))) {
        logError("%s: glibc %u.%u, needs %u.%u", __func__, version.major, version.minor, minGlibcMajor, minGlibcMinor);
        char text[160];
        std::snprintf(text, sizeof text, "This system is too old for the game. It has glibc %u.%u and the game needs %u.%u "
            "or later. Update the system.", version.major, version.minor, minGlibcMajor, minGlibcMinor);
        return text;
    }
    return {};
}

GpuSupport getGpuSupport(SDL_GPUDevice *device) {
    GpuSupport support;
    if (!device)
        return support;
    support.hasDevice = true;
    support.driver = SDL_GetGPUDeviceDriver(device);
    for (const RendererFormat &format : rendererFormats)
        if (support.missingFormat.empty() && !SDL_GPUTextureSupportsFormat(device, format.format, SDL_GPU_TEXTURETYPE_2D,
                SDL_GPU_TEXTUREUSAGE_SAMPLER | SDL_GPU_TEXTUREUSAGE_COLOR_TARGET))
            support.missingFormat = format.name;
    return support;
}

std::string checkGpuSupport(const GpuSupport &support) {
    if (!support.hasDevice) {
        logError("%s: no GPU device: %s", __func__, SDL_GetError());
        return "No graphics card the game can use was found. Update the graphics driver and start again.";
    }
    bool knownDriver = false;
    for (const std::string_view driver : rendererDrivers)
        knownDriver = knownDriver || support.driver == driver;
    if (!knownDriver) {
        logError("%s: GPU driver %s, needs vulkan or direct3d12", __func__, support.driver.c_str());
        return "The graphics driver can't run the game. Update the graphics driver and start again.";
    }
    if (!support.missingFormat.empty()) {
        logError("%s: %s lacks texture format %s", __func__, support.driver.c_str(), support.missingFormat.c_str());
        return "The graphics card is missing a feature the game needs. Update the graphics driver, or use a newer "
               "graphics card.";
    }
    return {};
}

u64 getFreeSpace(const std::filesystem::path &folder) {
    std::error_code error;
    std::filesystem::path existing = std::filesystem::absolute(folder, error);
    while (!existing.empty() && !std::filesystem::exists(existing, error) && existing != existing.parent_path())
        existing = existing.parent_path();
    const std::filesystem::space_info space = std::filesystem::space(existing, error);
    if (error) {
        logWarning("%s: %s: %s", __func__, existing.string().c_str(), error.message().c_str());
        return std::numeric_limits<u64>::max();
    }
    return space.available;
}

std::string checkFreeSpace(const std::filesystem::path &folder, u64 available, u64 needed) {
    if (available >= needed)
        return {};
    logError("%s: %s has %" PRIu64 " bytes free, needs %" PRIu64, __func__, folder.string().c_str(), available, needed);
    return "Not enough free space for the game files. They need " + std::to_string((needed + megabyte - 1) / megabyte)
        + " MB and the drive has " + std::to_string(available / megabyte) + " MB free. Free some space on the drive "
        "holding " + folder.string() + " and start again.";
}
}
