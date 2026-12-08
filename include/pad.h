#pragma once
#include "rumble.h"
#include "types.h"
#include <array>
#include <atomic>
#include <functional>
#include <mutex>
#include <optional>

namespace smt {
/// Digital pad buttons in the PS1's bit order (a set bit is a pressed button; the pad data holds them inverted).
enum PadButton : u16 {
    padSelect = 0x0001,
    padStart = 0x0008,
    padUp = 0x0010,
    padRight = 0x0020,
    padDown = 0x0040,
    padLeft = 0x0080,
    padL2 = 0x0100,
    padR2 = 0x0200,
    padL1 = 0x0400,
    padR1 = 0x0800,
    padTriangle = 0x1000,
    padCircle = 0x2000,
    padCross = 0x4000,
    padSquare = 0x8000,
};

/// Bytes of a port's data buffer (PadInitDirect): status, id, then the pad's data.
inline constexpr u32 padBufferSize = 34;
inline constexpr u8 padIdDigital = 0x41;
/// PadGetState results.
inline constexpr s32 padStateDisconnected = 0, padStateStable = 6;

/// Two controller ports. The window thread sets port 1's buttons; the vblank handler writes both ports' data into the
/// buffers the game gave PadInitDirect, as libpad's SIO work does in the vblank interrupt.
struct Pad {
    /// Sets or clears buttons of port 1; thread safe.
    void setButtons(u16 buttons, bool pressed);
    /// Replaces port 1's buttons; thread safe.
    void setState(u16 buttons);
    /// Sets whether a controller is plugged into port 1: when not, PadGetState reports disconnected and the buffer holds
    /// 0xFF as for an empty port. Thread safe. @return whether the state changed
    bool setConnected(bool connected);
    /// Remembers the port buffers (game addresses), and writes them at once.
    void init(GameAddr port1, GameAddr port2);
    /// Stops writing the buffers.
    void stop() { port1 = port2 = 0; }
    /// @return PadGetState of `port` (0x00 and 0x10 are ports 1 and 2)
    s32 getState(u32 port) const;
    /// Writes the buffers; the vblank handler (context is the Pad). A button pressed since the vblank before shows for
    /// two vblanks even when released, so a tap shorter than a 30 fps frame still reaches the game's pad read.
    static void onVblank(void *context);
    /// Makes the request at the strength setting, passes it to onRumble and keeps it for the window, merged with one
    /// not yet taken. Nothing when both motors are off. Game thread.
    void requestRumble(RumbleEvent event, u32 level);
    /// The request not yet sent, if any; thread safe.
    std::optional<RumbleRequest> takeRumble();

    std::mutex mutex;
    u16 buttons = 0;
    u16 taps = 0, lastTaps = 0;  ///< pressed since the vblank before, and in the interval before that
    std::atomic<bool> connected{true};
    GameAddr port1 = 0, port2 = 0;
    std::optional<RumbleRequest> rumble;  ///< for the window thread
    std::function<void(const RumbleRequest &)> onRumble;  ///< records each request (the driver's log, tests)
};
}
