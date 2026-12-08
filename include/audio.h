#pragma once
#include "config.h"
#include "spu.h"
#include "vblank.h"
#include <atomic>
#include <cstdio>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct SDL_AudioStream;

namespace smt {
/// Where the mixed samples go: an SDL audio device that also paces the vblanks (a window), or nowhere (headless runs
/// and tests). The samples are the same in both.
enum class AudioMode : u8 { device, silent };

/// Samples of output before vblank n at spuSampleRate.
u64 getVblankSampleTime(u64 vblank);

/// The sound output. A vblank handler, added before any other, mixes the period that ends at
/// that vblank, so the sequencer's key-ons at a vblank start the next period. With AudioMode::device the device's
/// demand releases the vblanks (VblankPacing::audio).
struct Audio {
    /// With AudioMode::device, opens the playback device named deviceName (the default when empty or not connected)
    /// paused; aborts when SDL fails. A non-empty dumpPath receives every mixed sample as a WAV file.
    Audio(Spu &spu, Vblank &vblank, AudioMode mode, const std::string &dumpPath, const std::string &deviceName = "");
    ~Audio();
    Audio(const Audio &) = delete;
    Audio &operator=(const Audio &) = delete;
    /// Starts the device; call after vblank.start.
    void start();

    /// Handles the loss of the playback device (SDL_EVENT_AUDIO_DEVICE_REMOVED): logs it and opens the named device,
    /// or the default, again. When that fails the vblanks run on the host clock and an open is tried every retryVblanks until it works.
    /// Window thread.
    void handleDeviceLost();

    /// Sets the device gain from the master volume (0 when unfocused and muteUnfocused) and the Spu's CD audio volume.
    /// The mixed samples and the WAV dump keep the game's levels apart from the movie volume. Window thread.
    void applySettings(const AudioSettings &settings, bool focused);

    /// Least vblanks of samples the device stream keeps queued or released beyond a request: the output latency.
    static constexpr u32 queueVblanks = 2;
    /// A device that takes no samples for this long has stalled: the vblanks run on the host clock until it takes
    /// samples again for stallResumeMilliseconds without such a gap. The longest gap measured in a normal run (PipeWire
    /// on an idle Linux PC, 4096 byte requests) is 44 ms, so 250 ms leaves about five times that.
    u32 stallMilliseconds = 250;
    u32 stallResumeMilliseconds = 1000;

    Spu &spu;
    Vblank &vblank;
    AudioMode mode;
    SDL_AudioStream *stream = nullptr;
    std::atomic<u64> mixed = 0;     ///< vblank periods mixed
    std::atomic<u64> underruns = 0; ///< device requests the stream could not fill, played as silence
    std::atomic<s64> largestRequest = 0; ///< bytes of the largest device request
    std::atomic<s64> longestRequestGap = 0; ///< nanoseconds of the longest time between device requests
    std::atomic<bool> stalled{false};  ///< the device takes no samples, the host clock releases the vblanks
    std::FILE *dump = nullptr;
    u32 dumpBytes = 0;              ///< sample bytes written to dump
    std::vector<s16> buffer;
    u32 retryVblanks = 120;         ///< vblanks between device opens after a loss
    u32 failOpens = 0;              ///< tests: the next opens fail
    std::string deviceName;         ///< audio.output_device; empty: the default device

private:
    bool reopenStream();
    void runWithoutDevice();
    void watchStall();
    std::thread stallWatch;
    std::atomic<s64> lastRequest{0};  ///< steady clock nanoseconds of the last device request
    std::mutex streamLock;          ///< stream and gain, between the vblank thread and a reopen
    float gain = 1.0f;              ///< of the device stream
    std::thread fallback;
    std::atomic<bool> fallbackActive{false};
    std::atomic<bool> closing{false};
    bool warnedPut = false;
    void mixVblank();
    static void onVblank(void *context);
    static void requestSamples(void *context, SDL_AudioStream *stream, int additional, int total);
};
}
