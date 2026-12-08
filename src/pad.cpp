#include "pad.h"
#include "game.h"
#include "native_cpp.h"
#include "runtime.h"
#include <algorithm>
#include <utility>

namespace smt {
namespace {
void writeDigital(GameAddr port, u16 pressed) {
    auto &data = at<std::array<u8, padBufferSize>>(port);
    data.fill(0);
    data[1] = padIdDigital;
    data[2] = static_cast<u8>(~pressed);
    data[3] = static_cast<u8>(~pressed >> 8);
}
}

void Pad::setButtons(u16 mask, bool pressed) {
    std::lock_guard hold(mutex);
    buttons = static_cast<u16>(pressed ? buttons | mask : buttons & ~mask);
    if (pressed)
        taps |= mask;
}

void Pad::setState(u16 state) {
    std::lock_guard hold(mutex);
    buttons = state;
}

void Pad::init(GameAddr first, GameAddr second) {
    port1 = first;
    port2 = second;
    onVblank(this);
}

bool Pad::setConnected(bool value) { return connected.exchange(value) != value; }

void Pad::requestRumble(RumbleEvent event, u32 level) {
    const RumbleRequest request = makeRumbleRequest(event, level, getRumbleStrength());
    if (!request.low && !request.high)
        return;
    if (onRumble)
        onRumble(request);
    std::lock_guard hold(mutex);
    if (!rumble)
        rumble = request;
    else
        rumble = {.event = request.event, .level = request.level, .low = std::max(rumble->low, request.low),
            .high = std::max(rumble->high, request.high),
            .milliseconds = std::max(rumble->milliseconds, request.milliseconds)};
}

std::optional<RumbleRequest> Pad::takeRumble() {
    std::lock_guard hold(mutex);
    return std::exchange(rumble, std::nullopt);
}

s32 Pad::getState(u32 port) const { return port == 0 && port1 && connected ? padStateStable : padStateDisconnected; }

void Pad::onVblank(void *context) {
    Pad &pad = *static_cast<Pad *>(context);
    if (pad.port1 && !pad.connected) {
        auto &data = at<std::array<u8, padBufferSize>>(pad.port1);
        data.fill(0);
        data[0] = 0xFF;
    } else if (pad.port1) {
        std::lock_guard hold(pad.mutex);
        writeDigital(pad.port1, pad.buttons | pad.taps | pad.lastTaps);
        pad.lastTaps = std::exchange(pad.taps, 0);
    }
    if (pad.port2) {
        auto &data = at<std::array<u8, padBufferSize>>(pad.port2);
        data.fill(0);
        data[0] = 0xFF;
    }
}
}

// Natives of libpad: replace.tsv rows "pad service".
using namespace smt;

extern "C" s32 PadInitDirect(s32 p0, s32 p1) {
    getRuntime().pad.init(static_cast<u32>(p0), static_cast<u32>(p1));
    return 1;
}

extern "C" s32 PadStartCom(void) { return 1; }

extern "C" s32 PadStopCom(void) {
    getRuntime().pad.stop();
    return 1;
}

extern "C" s32 PadGetState(s32 p0) { return getRuntime().pad.getState(static_cast<u32>(p0)); }

/// A game event's rumble (src/patch.c), with the setting on.
extern "C" void smtRumble(u32 event, u32 level) {
    if (smtGetRumble() == RUMBLE_ON)
        getRuntime().pad.requestRumble(static_cast<RumbleEvent>(event), level);
}

extern "C" s32 PadSetAct(s32 p0, s32 p1, s8 p2) {
    (void)p0, (void)p1, (void)p2;
    return 1;
}
