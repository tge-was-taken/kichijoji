#include "pad.h"
#include "config.h"
#include <doctest.h>
#include <cstdint>
#include <vector>

using namespace smt;

namespace {
alignas(16) std::array<u8, padBufferSize> port1, port2;
GameAddr getAddress(const void *pointer) { return static_cast<GameAddr>(reinterpret_cast<std::uintptr_t>(pointer)); }
}

TEST_CASE("the vblank handler writes active low button bytes") {
    Pad pad;
    pad.init(getAddress(&port1), getAddress(&port2));
    CHECK(port1[0] == 0);
    CHECK(port1[1] == padIdDigital);
    CHECK(port1[2] == 0xFF);
    CHECK(port1[3] == 0xFF);
    CHECK(port2[0] == 0xFF);
    pad.setButtons(padStart | padCross, true);
    Pad::onVblank(&pad);
    CHECK(port1[2] == static_cast<u8>(~padStart));
    CHECK(port1[3] == static_cast<u8>(~(padCross >> 8)));
    pad.setButtons(padStart, false);
    Pad::onVblank(&pad);
    CHECK(port1[2] == static_cast<u8>(~padStart));
    Pad::onVblank(&pad);
    CHECK(port1[2] == 0xFF);
    pad.setState(padLeft);
    Pad::onVblank(&pad);
    CHECK(port1[2] == static_cast<u8>(~padLeft));
    CHECK(port1[3] == 0xFF);
}

TEST_CASE("a tap between two vblanks shows for two vblanks, a 30 fps frame") {
    Pad pad;
    pad.init(getAddress(&port1), getAddress(&port2));
    pad.setButtons(padCircle, true);
    pad.setButtons(padCircle, false);
    Pad::onVblank(&pad);
    CHECK(port1[3] == static_cast<u8>(~(padCircle >> 8)));
    Pad::onVblank(&pad);
    CHECK(port1[3] == static_cast<u8>(~(padCircle >> 8)));
    Pad::onVblank(&pad);
    CHECK(port1[3] == 0xFF);
    // A button held longer is released at the vblank after its release.
    pad.setButtons(padStart, true);
    Pad::onVblank(&pad);
    Pad::onVblank(&pad);
    pad.setButtons(padStart, false);
    Pad::onVblank(&pad);
    CHECK(port1[2] == 0xFF);
}

TEST_CASE("only port 1 is connected, and only once the game gave its buffers") {
    Pad pad;
    CHECK(pad.getState(0x00) == padStateDisconnected);
    pad.init(getAddress(&port1), getAddress(&port2));
    CHECK(pad.getState(0x00) == padStateStable);
    CHECK(pad.getState(0x10) == padStateDisconnected);
    pad.stop();
    CHECK(pad.getState(0x00) == padStateDisconnected);
}

TEST_CASE("an unplugged pad reads as disconnected and reconnects") {
    Pad pad;
    pad.init(getAddress(&port1), getAddress(&port2));
    CHECK(pad.getState(0) == padStateStable);
    pad.setButtons(padCross, true);
    CHECK(pad.setConnected(false));
    CHECK_FALSE(pad.setConnected(false));
    CHECK(pad.getState(0) == padStateDisconnected);
    Pad::onVblank(&pad);
    CHECK(port1[0] == 0xFF);
    CHECK(port1[1] == 0);
    CHECK(pad.setConnected(true));
    CHECK(pad.getState(0) == padStateStable);
    Pad::onVblank(&pad);
    CHECK(port1[0] == 0);
    CHECK(port1[1] == padIdDigital);
}

TEST_CASE("rumble requests are recorded, merged by the larger motor and skipped when silent") {
    Pad pad;
    std::vector<RumbleRequest> seen;
    pad.onRumble = [&](const RumbleRequest &request) { seen.push_back(request); };
    applyRumbleSettings(InputSettings());
    pad.requestRumble(RumbleEvent::partyHit, 100);
    pad.requestRumble(RumbleEvent::demonDeath, 100);
    REQUIRE(seen.size() == 2);
    const auto taken = pad.takeRumble();
    REQUIRE(taken);
    CHECK(taken->low == seen[1].low);
    CHECK(taken->high == seen[0].high);
    CHECK(taken->milliseconds == seen[1].milliseconds);
    CHECK_FALSE(pad.takeRumble());
    InputSettings off;
    off.rumbleStrength = 0;
    applyRumbleSettings(off);
    pad.requestRumble(RumbleEvent::critical, 100);
    CHECK(seen.size() == 2);
    CHECK_FALSE(pad.takeRumble());
    applyRumbleSettings(InputSettings());
}
