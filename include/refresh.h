#pragma once
#include "types.h"
#include <optional>
#include <span>
#include <string>
#include <vector>

namespace smt {
/// Refresh rates in Hz a display shows; maximum 0 when not known.
struct RefreshRange {
    double minimum = 0, maximum = 0;
    bool operator==(const RefreshRange &) const = default;
};

/// The VRR minimum assumed when the display's range is not known: where most VRR TVs and monitors start.
inline constexpr double assumedVrrMinimum = 48;
/// Presents per image at most when repeating images to stay inside a VRR range.
inline constexpr u32 maxPresentRepeats = 16;

/// The VRR range an EDID gives: the HDMI Forum VSDB or SCDB (VRRmin, VRRmax), the AMD FreeSync VSDB, or the base
/// block's range limits when it sets continuous frequency. None when it has none of them.
std::optional<RefreshRange> parseEdidRange(std::span<const u8> edid);
/// The EDID's monitor name descriptor, empty when it has none.
std::string getEdidName(std::span<const u8> edid);

/// The EDID of the monitor a window is on: `nativeWindow` is its HWND on Windows; on Linux the DRM connector whose
/// name or monitor name is in `displayName`, or the only one connected. Empty when none is found; `source` names it.
std::vector<u8> readMonitorEdid(void *nativeWindow, const std::string &displayName, std::string &source);

/// Presents per image for images `imageRate` per second, each shown that many times evenly apart: the smallest count
/// that puts the present rate at or over the range's minimum, 1 when it is already.
u32 countPresentRepeats(double imageRate, const RefreshRange &range);
/// Whole refreshes per image for an FPS cap with V-Sync: the nearest to the cap, at least one.
u32 countCapRefreshes(u32 cap, double refreshRate);
/// The images per second a cap shows with V-Sync: the refresh rate over countCapRefreshes; 0 (no cap) stays 0.
double getVsyncCapRate(u32 cap, double refreshRate);
/// Whether V-Sync shows every image of `cap` for the same whole number of refreshes; 0 (no cap) always does.
bool isEvenCap(u32 cap, double refreshRate);
}
