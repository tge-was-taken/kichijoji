#include "rumble.h"
#include "config.h"
#include <algorithm>
#include <atomic>

namespace smt {
static_assert(static_cast<u32>(Rumble::off) == RUMBLE_OFF && static_cast<u32>(Rumble::on) == RUMBLE_ON);
static_assert(static_cast<u32>(RumbleEvent::shake) == RUMBLE_SHAKE &&
    static_cast<u32>(RumbleEvent::partyHit) == RUMBLE_PARTY_HIT &&
    static_cast<u32>(RumbleEvent::heroDamage) == RUMBLE_HERO_DAMAGE &&
    static_cast<u32>(RumbleEvent::critical) == RUMBLE_CRITICAL &&
    static_cast<u32>(RumbleEvent::demonDeath) == RUMBLE_DEMON_DEATH);

namespace {
// Set from the settings on the window thread, read by game code on the game thread.
std::atomic<u32> rumble{RUMBLE_OFF};
std::atomic<u32> rumbleStrength{100};

constexpr u32 percent = 100;

// An event's motors at level 100 and strength 100: low is the heavy motor, high the light one.
struct RumbleMotors {
    std::string_view name;
    u16 low, high;
    u32 milliseconds;
};

// The shake lasts one cycle of animShakeStep (10 steps and the restart, 11 frames at 30 fps) and a little more, so the
// next cycle's request follows without a gap.
constexpr RumbleMotors rumbleMotors[] = {
    {"shake", 0xC000, 0x6000, 400},
    {"party_hit", 0x5000, 0x8000, 150},
    {"hero_damage", 0x9000, 0xB000, 200},
    {"critical", 0xFFFF, 0xFFFF, 300},
    {"demon_death", 0xB000, 0x3000, 400},
};

u16 scaleMotor(u16 full, u32 level, u32 strength) {
    return static_cast<u16>(u64{full} * std::min(level, u32{RUMBLE_LEVEL_FULL}) * std::min(strength, percent) /
        (u64{RUMBLE_LEVEL_FULL} * percent));
}
}

void applyRumbleSettings(const InputSettings &input) {
    rumble.store(static_cast<u32>(input.rumble), std::memory_order_relaxed);
    rumbleStrength.store(input.rumbleStrength, std::memory_order_relaxed);
}

u32 getRumbleStrength() { return rumbleStrength.load(std::memory_order_relaxed); }

RumbleRequest makeRumbleRequest(RumbleEvent event, u32 level, u32 strength) {
    const RumbleMotors &motors = rumbleMotors[static_cast<u32>(event)];
    return {.event = event, .level = std::min(level, u32{RUMBLE_LEVEL_FULL}),
        .low = scaleMotor(motors.low, level, strength), .high = scaleMotor(motors.high, level, strength),
        .milliseconds = motors.milliseconds};
}

RumbleRequest makeRumblePreview(u32 strength) {
    return makeRumbleRequest(RumbleEvent::heroDamage, RUMBLE_LEVEL_FULL, strength);
}

std::string_view getRumbleEventName(RumbleEvent event) { return rumbleMotors[static_cast<u32>(event)].name; }
}

extern "C" smt::u32 smtGetRumble(void) {
    return smt::rumble.load(std::memory_order_relaxed);
}
