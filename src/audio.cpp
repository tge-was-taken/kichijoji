#include "log.h"
#include "audio.h"
#include "gpu.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <utility>

namespace smt {
namespace {
constexpr u32 stereoFrameBytes = 2 * sizeof(s16);
constexpr SDL_AudioSpec deviceSpec{SDL_AUDIO_S16, 2, spuSampleRate};
// GPU half clocks per vblank and per second: vblankRate as integers.
constexpr u64 clocksPerVblank = 6825 * 263;
constexpr u64 clocksPerSecond = 2 * 53'693'175;
constexpr u32 wavHeaderBytes = 44;

void putLittle(std::array<u8, wavHeaderBytes> &header, u32 offset, u32 value, u32 size) {
    for (u32 i = 0; i < size; ++i)
        header[offset + i] = static_cast<u8>(value >> (i * 8));
}

// The playback device called name, or the default device when name is empty or not connected.
SDL_AudioDeviceID findPlaybackDevice(const std::string &name) {
    if (name.empty())
        return SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    int count = 0;
    SDL_AudioDeviceID *devices = SDL_GetAudioPlaybackDevices(&count);
    SDL_AudioDeviceID found = SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK;
    for (int i = 0; devices && i < count; ++i)
        if (const char *deviceName = SDL_GetAudioDeviceName(devices[i]); deviceName && name == deviceName) {
            found = devices[i];
            break;
        }
    SDL_free(devices);
    if (found == SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK)
        logWarning("%s: no playback device %s, using the default", __func__, name.c_str());
    return found;
}

// A 16-bit stereo PCM WAV header for `dataBytes` of samples.
std::array<u8, wavHeaderBytes> getWavHeader(u32 dataBytes) {
    std::array<u8, wavHeaderBytes> header{};
    std::memcpy(&header[0], "RIFF", 4);
    putLittle(header, 4, 36 + dataBytes, 4);
    std::memcpy(&header[8], "WAVEfmt ", 8);
    putLittle(header, 16, 16, 4);
    putLittle(header, 20, 1, 2);
    putLittle(header, 22, 2, 2);
    putLittle(header, 24, spuSampleRate, 4);
    putLittle(header, 28, spuSampleRate * stereoFrameBytes, 4);
    putLittle(header, 32, stereoFrameBytes, 2);
    putLittle(header, 34, 16, 2);
    std::memcpy(&header[36], "data", 4);
    putLittle(header, 40, dataBytes, 4);
    return header;
}

using Clock = std::chrono::steady_clock;

s64 getClockNanoseconds() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count();
}

void writeOrAbort(std::FILE *file, const void *data, std::size_t size) {
    if (std::fwrite(data, 1, size, file) != size) {
        logError("%s: write failed", __func__);
        std::abort();
    }
}
}

u64 getVblankSampleTime(u64 vblank) { return vblank * spuSampleRate * clocksPerVblank / clocksPerSecond; }

Audio::Audio(Spu &spu, Vblank &vblank, AudioMode mode, const std::string &dumpPath, const std::string &deviceName)
    : spu(spu), vblank(vblank), mode(mode), deviceName(deviceName) {
    vblank.addHandler(onVblank, this);
    if (!dumpPath.empty()) {
        dump = std::fopen(dumpPath.c_str(), "wb");
        if (!dump) {
            logError("%s: can't open %s", __func__, dumpPath.c_str());
            std::abort();
        }
        const auto header = getWavHeader(0);
        writeOrAbort(dump, header.data(), header.size());
    }
    if (mode != AudioMode::device)
        return;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO))
        failSdl("SDL_InitSubSystem");
    stream = SDL_OpenAudioDeviceStream(findPlaybackDevice(deviceName), &deviceSpec, requestSamples, this);
    if (!stream)
        failSdl("SDL_OpenAudioDeviceStream");
}

Audio::~Audio() {
    closing = true;
    if (fallback.joinable())
        fallback.join();
    if (stallWatch.joinable())
        stallWatch.join();
    if (stream) {
        SDL_DestroyAudioStream(stream);
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    if (dump) {
        const auto header = getWavHeader(dumpBytes);
        if (std::fseek(dump, 0, SEEK_SET) != 0) {
            logError("%s: seek failed", __func__);
            std::abort();
        }
        writeOrAbort(dump, header.data(), header.size());
        std::fclose(dump);
    }
}

void Audio::start() {
    if (!stream)
        return;
    // Silence for the first request, which comes before any vblank has run.
    const std::vector<s16> silence(getVblankSampleTime(queueVblanks) * 2);
    if (!SDL_PutAudioStreamData(stream, silence.data(), static_cast<int>(silence.size() * sizeof(s16))))
        failSdl("SDL_PutAudioStreamData");
    lastRequest.store(getClockNanoseconds());
    if (!SDL_ResumeAudioStreamDevice(stream))
        failSdl("SDL_ResumeAudioStreamDevice");
    stallWatch = std::thread([this] { watchStall(); });
}

// Releases a vblank per period on the host clock while the device takes no samples, from stallMilliseconds after its
// last request until it has taken them for stallResumeMilliseconds without such a gap. Starting and ending add no
// vblanks to catch up, so the game does not jump.
void Audio::watchStall() {
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / vblankRate));
    const s64 limit = static_cast<s64>(stallMilliseconds) * 1'000'000;
    const s64 resume = static_cast<s64>(stallResumeMilliseconds) * 1'000'000;
    s64 steadySince = 0;
    auto next = Clock::now();
    while (!closing) {
        next += period;
        std::this_thread::sleep_until(next);
        if (Clock::now() - next > period)
            next = Clock::now();
        const s64 now = getClockNanoseconds();
        if (fallbackActive) {
            steadySince = now;
            continue;
        }
        const s64 gap = now - lastRequest.load();
        if (gap >= limit)
            steadySince = now;
        if (!stalled) {
            if (gap < limit)
                continue;
            stalled = true;
            logWarning("audio device took no samples for %lld ms, the vblanks run on the host clock",
                static_cast<long long>(gap / 1'000'000));
        } else if (now - steadySince >= resume) {
            stalled = false;
            logInfo("audio device takes samples again, the vblanks follow it");
            continue;
        }
        vblank.allowVblank();
    }
}

// Opens the named or default device again with silence queued; false when it fails.
bool Audio::reopenStream() {
    if (failOpens) {
        --failOpens;
        logError("%s: simulated failure", __func__);
        return false;
    }
    SDL_AudioStream *opened = SDL_OpenAudioDeviceStream(findPlaybackDevice(deviceName), &deviceSpec, requestSamples, this);
    if (!opened) {
        logError("%s: SDL_OpenAudioDeviceStream: %s", __func__, SDL_GetError());
        return false;
    }
    const std::vector<s16> silence(getVblankSampleTime(queueVblanks) * 2);
    if (!SDL_PutAudioStreamData(opened, silence.data(), static_cast<int>(silence.size() * sizeof(s16))) ||
        !SDL_ResumeAudioStreamDevice(opened)) {
        logError("%s: %s", __func__, SDL_GetError());
        SDL_DestroyAudioStream(opened);
        return false;
    }
    std::lock_guard hold(streamLock);
    stream = opened;
    warnedPut = false;
    lastRequest.store(getClockNanoseconds());
    if (!SDL_SetAudioStreamGain(stream, gain))
        logWarning("%s: SDL_SetAudioStreamGain: %s", __func__, SDL_GetError());
    return true;
}

void Audio::applySettings(const AudioSettings &settings, bool focused) {
    constexpr float percent = 100.0f;
    spu.setMovieVolume(settings.movieVolume);
    std::lock_guard hold(streamLock);
    gain = settings.muteUnfocused && !focused ? 0.0f : static_cast<float>(settings.masterVolume) / percent;
    if (stream && !SDL_SetAudioStreamGain(stream, gain))
        logWarning("%s: SDL_SetAudioStreamGain: %s", __func__, SDL_GetError());
}

// Releases a vblank per period on the host clock while no device asks for samples.
void Audio::runWithoutDevice() {
    const auto period = std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(1.0 / vblankRate));
    auto next = Clock::now();
    for (u32 ticks = 1; !closing; ++ticks) {
        next += period;
        std::this_thread::sleep_until(next);
        vblank.allowVblank();
        if (ticks % retryVblanks == 0 && reopenStream()) {
            logInfo("audio device opened again");
            break;
        }
    }
    fallbackActive = false;
}

void Audio::handleDeviceLost() {
    if (mode != AudioMode::device || fallbackActive)
        return;
    if (fallback.joinable())
        fallback.join();
    logWarning("audio device lost, opening it again");
    SDL_AudioStream *old;
    {
        std::lock_guard hold(streamLock);
        old = std::exchange(stream, nullptr);
    }
    if (old)
        SDL_DestroyAudioStream(old);
    if (reopenStream()) {
        logInfo("audio device opened again");
        return;
    }
    logError("no audio device, the game runs without sound until one opens");
    fallbackActive = true;
    fallback = std::thread([this] { runWithoutDevice(); });
}

void Audio::mixVblank() {
    const u64 period = mixed.load();
    buffer.resize((getVblankSampleTime(period + 1) - getVblankSampleTime(period)) * 2);
    spu.mix(buffer);
    const auto bytes = static_cast<u32>(buffer.size() * sizeof(s16));
    {
        std::lock_guard hold(streamLock);
        // A stalled device's queue stays at the usual latency, so the device plays no old samples when it resumes.
        const bool full = stalled && stream &&
                          SDL_GetAudioStreamQueued(stream) >= static_cast<int>(bytes * queueVblanks) + largestRequest.load();
        if (stream && !full && !SDL_PutAudioStreamData(stream, buffer.data(), static_cast<int>(bytes)) && !warnedPut) {
            warnedPut = true;
            logWarning("%s: SDL_PutAudioStreamData: %s", __func__, SDL_GetError());
        }
    }
    if (dump) {
        writeOrAbort(dump, buffer.data(), bytes);
        dumpBytes += bytes;
    }
    mixed.store(period + 1);
}

void Audio::onVblank(void *context) { static_cast<Audio *>(context)->mixVblank(); }

// Releases vblanks until the queued samples and the periods of released vblanks not yet mixed cover this request and
// the largest one seen, at least queueVblanks: the vblank thread puts the samples after the request returns, so the
// next request has to find its samples queued already. Any additional amount is played as silence.
void Audio::requestSamples(void *context, SDL_AudioStream *stream, int additional, int total) {
    Audio &audio = *static_cast<Audio *>(context);
    const s64 now = getClockNanoseconds();
    audio.longestRequestGap.store(std::max(audio.longestRequestGap.load(), now - audio.lastRequest.exchange(now)));
    if (additional > 0)
        audio.underruns.fetch_add(1);
    if (audio.stalled)
        return;
    constexpr s64 periodBytes = spuSampleRate * clocksPerVblank / clocksPerSecond * stereoFrameBytes;
    const s64 largest = std::max<s64>(audio.largestRequest.load(), total);
    audio.largestRequest.store(largest);
    const s64 queued = SDL_GetAudioStreamQueued(stream);
    const s64 released = static_cast<s64>(audio.vblank.allowed.load()) - static_cast<s64>(audio.mixed.load());
    const s64 target = total + std::max<s64>(queueVblanks * periodBytes, largest);
    for (s64 covered = queued + std::max<s64>(released, 0) * periodBytes; covered < target; covered += periodBytes)
        audio.vblank.allowVblank();
}
}
