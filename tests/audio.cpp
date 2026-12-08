#include "audio.h"
#include <SDL3/SDL.h>
#include <doctest.h>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <thread>

using namespace smt;

TEST_CASE("vblank periods are 44100 Hz samples at the NTSC vblank rate") {
    CHECK(getVblankSampleTime(0) == 0);
    CHECK(getVblankSampleTime(1) == 737);
    CHECK(getVblankSampleTime(4) == 2948);  // 737.11 per vblank
    CHECK(getVblankSampleTime(2 * 53693175) == 44100ull * 6825 * 263);
}

TEST_CASE("silent audio mixes one period per vblank and dumps it as WAV") {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "smt-audio-test.wav";
    {
        InterruptMask mask;
        Spu spu;
        Vblank vblank(mask, VblankPacing::free);
        Audio audio(spu, vblank, AudioMode::silent, path.string());
        vblank.start();
        vblank.waitForCount(10);
        CHECK(audio.mixed.load() == 10);
        CHECK(spu.sample == getVblankSampleTime(10));
        vblank.stop();
    }
    CHECK(std::filesystem::file_size(path) == 44 + getVblankSampleTime(10) * 4);
    std::FILE *file = std::fopen(path.string().c_str(), "rb");
    REQUIRE(file);
    u8 header[44];
    REQUIRE(std::fread(header, 1, sizeof(header), file) == sizeof(header));
    std::fclose(file);
    CHECK(header[0] == 'R');
    CHECK((header[40] | header[41] << 8 | header[42] << 16) == static_cast<s32>(getVblankSampleTime(10) * 4));
    std::filesystem::remove(path);
}

TEST_CASE("a lost audio device is opened again, and the vblanks run while there is none") {
#ifdef _WIN32
    _putenv_s("SDL_AUDIODRIVER", "dummy");
#else
    setenv("SDL_AUDIODRIVER", "dummy", 1);
#endif
    InterruptMask mask;
    Spu spu;
    Vblank vblank(mask, VblankPacing::audio);
    Audio audio(spu, vblank, AudioMode::device, "");
    vblank.start();
    audio.start();
    audio.handleDeviceLost();
    CHECK(audio.stream);
    // The next opens fail: the clock releases the vblanks until the retry works.
    audio.retryVblanks = 20;
    audio.failOpens = 2;
    audio.handleDeviceLost();
    CHECK_FALSE(audio.stream);
    vblank.waitForCount(vblank.getCount() + 50);
    audio.handleDeviceLost();  // ignored while the retries run, or runs once they have ended
    for (s32 wait = 0; wait < 100 && !audio.stream; ++wait)
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    CHECK(audio.stream);
    vblank.stop();
}

TEST_CASE("a device that takes no samples hands the vblanks to the host clock until it takes them again") {
#ifdef _WIN32
    _putenv_s("SDL_AUDIODRIVER", "dummy");
#else
    setenv("SDL_AUDIODRIVER", "dummy", 1);
#endif
    using Clock = std::chrono::steady_clock;
    InterruptMask mask;
    Spu spu;
    Vblank vblank(mask, VblankPacing::audio);
    Audio audio(spu, vblank, AudioMode::device, "");
    audio.stallMilliseconds = 100;
    audio.stallResumeMilliseconds = 300;
    vblank.start();
    audio.start();
    vblank.waitForCount(vblank.getCount() + 10);
    CHECK_FALSE(audio.stalled);
    // A paused device takes no samples: without the host clock this wait would not end.
    REQUIRE(SDL_PauseAudioStreamDevice(audio.stream));
    vblank.waitForCount(vblank.getCount() + 30);
    CHECK(audio.stalled);
    const u32 before = vblank.getCount();
    const auto start = Clock::now();
    REQUIRE(SDL_ResumeAudioStreamDevice(audio.stream));
    for (s32 wait = 0; wait < 100 && audio.stalled; ++wait)
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    CHECK_FALSE(audio.stalled);
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    // No catching up at either switch: the vblanks follow the console rate, plus the device queue.
    const double seconds = std::chrono::duration<double>(Clock::now() - start).count();
    CHECK(vblank.getCount() - before <= static_cast<u32>(seconds * vblankRate) + 10);
    CHECK(vblank.getCount() - before >= static_cast<u32>(seconds * vblankRate * 0.8));
    vblank.stop();
}
