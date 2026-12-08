#include "refresh.h"
#include <algorithm>
#include <cmath>

namespace smt {
namespace {
constexpr std::size_t edidBlockSize = 128;
constexpr u8 edidHeader[] = {0x00, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0x00};
constexpr std::size_t descriptorStart = 54, descriptorSize = 18, descriptorCount = 4;
constexpr u8 rangeDescriptor = 0xFD, nameDescriptor = 0xFC;
constexpr std::size_t featuresByte = 24, extensionCountByte = 126;
constexpr u8 continuousFrequency = 0x01;
constexpr u8 ctaExtension = 0x02;
constexpr u8 vendorBlock = 3, extendedBlock = 7, hdmiForumScdb = 0x79;
// IEEE OUIs as they sit in a vendor block, low byte first.
constexpr u8 hdmiForumOui[] = {0xD8, 0x5D, 0xC4}, amdOui[] = {0x1A, 0x00, 0x00};
// Byte offsets from a data block's header byte. The HF-SCDB keeps the HF-VSDB layout, its OUI bytes reserved.
constexpr std::size_t hdmiVrrByte = 9, amdMinimumByte = 6, amdMaximumByte = 7;
// Whole refreshes per image within this of a whole number are even (59.94 Hz at a cap of 30).
constexpr double evenTolerance = 0.02;

bool hasHeader(std::span<const u8> edid) {
    return edid.size() >= edidBlockSize && std::equal(std::begin(edidHeader), std::end(edidHeader), edid.begin());
}

std::span<const u8> findDescriptor(std::span<const u8> edid, u8 tag) {
    for (std::size_t i = 0; i < descriptorCount; ++i) {
        const std::span<const u8> descriptor = edid.subspan(descriptorStart + i * descriptorSize, descriptorSize);
        if (!descriptor[0] && !descriptor[1] && !descriptor[2] && descriptor[3] == tag)
            return descriptor;
    }
    return {};
}

std::optional<RefreshRange> parseHdmiForumBlock(std::span<const u8> block) {
    if (block.size() <= hdmiVrrByte + 1)
        return std::nullopt;
    const u8 minimum = block[hdmiVrrByte] & 0x3F;
    const u32 maximum = (static_cast<u32>(block[hdmiVrrByte] >> 6) << 8) | block[hdmiVrrByte + 1];
    if (!minimum)
        return std::nullopt;
    return RefreshRange{static_cast<double>(minimum), static_cast<double>(maximum)};
}

std::optional<RefreshRange> parseAmdBlock(std::span<const u8> block) {
    if (block.size() <= amdMaximumByte || !block[amdMinimumByte])
        return std::nullopt;
    return RefreshRange{static_cast<double>(block[amdMinimumByte]), static_cast<double>(block[amdMaximumByte])};
}

// The data blocks of a CTA-861 extension: the HDMI Forum range first, then AMD's.
std::optional<RefreshRange> parseCtaRange(std::span<const u8> extension) {
    std::optional<RefreshRange> hdmi, amd;
    const std::size_t end = std::min<std::size_t>(extension[2], edidBlockSize - 1);
    for (std::size_t at = 4; at < end;) {
        const u8 tag = extension[at] >> 5;
        const std::size_t length = extension[at] & 0x1F;
        if (at + 1 + length > end)
            break;
        const std::span<const u8> block = extension.subspan(at, length + 1);
        if (tag == vendorBlock && length >= 3) {
            if (std::equal(std::begin(hdmiForumOui), std::end(hdmiForumOui), block.begin() + 1))
                hdmi = hdmi ? hdmi : parseHdmiForumBlock(block);
            else if (std::equal(std::begin(amdOui), std::end(amdOui), block.begin() + 1))
                amd = amd ? amd : parseAmdBlock(block);
        } else if (tag == extendedBlock && length >= 1 && block[1] == hdmiForumScdb)
            hdmi = hdmi ? hdmi : parseHdmiForumBlock(block);
        at += length + 1;
    }
    return hdmi ? hdmi : amd;
}
}

std::optional<RefreshRange> parseEdidRange(std::span<const u8> edid) {
    if (!hasHeader(edid))
        return std::nullopt;
    const std::size_t extensions = std::min<std::size_t>(edid[extensionCountByte], edid.size() / edidBlockSize - 1);
    for (std::size_t i = 1; i <= extensions; ++i)
        if (const std::span<const u8> extension = edid.subspan(i * edidBlockSize, edidBlockSize);
            extension[0] == ctaExtension)
            if (const auto range = parseCtaRange(extension))
                return range;
    // Range limits are the timings a display takes; only with continuous frequency do they say it follows the rate.
    const std::span<const u8> limits = findDescriptor(edid, rangeDescriptor);
    if (limits.empty() || !(edid[featuresByte] & continuousFrequency))
        return std::nullopt;
    const u32 minimum = limits[5] + (limits[4] & 0x01 ? 255u : 0u), maximum = limits[6] + (limits[4] & 0x02 ? 255u : 0u);
    if (!minimum || maximum < minimum)
        return std::nullopt;
    return RefreshRange{static_cast<double>(minimum), static_cast<double>(maximum)};
}

std::string getEdidName(std::span<const u8> edid) {
    if (!hasHeader(edid))
        return {};
    const std::span<const u8> descriptor = findDescriptor(edid, nameDescriptor);
    if (descriptor.empty())
        return {};
    std::string name(descriptor.begin() + 5, std::ranges::find(descriptor.subspan(5), '\n'));
    while (!name.empty() && name.back() == ' ')
        name.pop_back();
    return name;
}

u32 countPresentRepeats(double imageRate, const RefreshRange &range) {
    if (imageRate <= 0 || imageRate >= range.minimum)
        return 1;
    return static_cast<u32>(std::clamp(std::ceil(range.minimum / imageRate - 1e-9), 1.0,
        static_cast<double>(maxPresentRepeats)));
}

u32 countCapRefreshes(u32 cap, double refreshRate) {
    return cap ? static_cast<u32>(std::max(1.0, std::round(refreshRate / cap))) : 1;
}

double getVsyncCapRate(u32 cap, double refreshRate) {
    return cap ? refreshRate / countCapRefreshes(cap, refreshRate) : 0;
}

bool isEvenCap(u32 cap, double refreshRate) {
    if (!cap)
        return true;
    const double refreshes = refreshRate / cap;
    return refreshes >= 1 - evenTolerance && std::abs(refreshes - std::round(refreshes)) <= evenTolerance;
}
}
