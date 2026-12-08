#pragma once
/* Gamepad rumble from game events (docs/settings.md). C units include a2c.h first. */

/* Rumble values, in the order of smt::Rumble. */
#define RUMBLE_OFF 0
#define RUMBLE_ON 1

/* Rumble events, in the order of smt::RumbleEvent. */
#define RUMBLE_SHAKE 0        /* one cycle of an event picture's shake */
#define RUMBLE_PARTY_HIT 1    /* a party member other than the hero takes battle damage */
#define RUMBLE_HERO_DAMAGE 2  /* the hero takes battle or trap damage */
#define RUMBLE_CRITICAL 3     /* the skill Critical hits */
#define RUMBLE_DEMON_DEATH 4  /* an enemy or a party demon dies */

/* An event's level: 100 runs its motors at their full values (before the strength setting). */
#define RUMBLE_LEVEL_FULL 100

#ifdef __cplusplus
#include "types.h"
#include <string_view>
extern "C" smt::u32 smtGetRumble(void);
extern "C" void smtRumble(smt::u32 event, smt::u32 level);
namespace smt {
struct InputSettings;
enum class RumbleEvent : u8 { shake, partyHit, heroDamage, critical, demonDeath };

/// One SDL_RumbleGamepad call: motor speeds 0-0xFFFF for a duration.
struct RumbleRequest {
    RumbleEvent event = RumbleEvent::shake;
    u32 level = 0;  ///< 0-100, from the game (shake amplitude, damage against max HP)
    u16 low = 0, high = 0;
    u32 milliseconds = 0;
    bool operator==(const RumbleRequest &) const = default;
};

/// Sets the rumble settings the game code reads; any thread.
void applyRumbleSettings(const InputSettings &input);
u32 getRumbleStrength();
/// The motors of event at level (0-100), scaled by strength (percent).
RumbleRequest makeRumbleRequest(RumbleEvent event, u32 level, u32 strength);
/// The pulse the options screen sends while a rumble row is focused (and the window sends on a settings change).
RumbleRequest makeRumblePreview(u32 strength);
std::string_view getRumbleEventName(RumbleEvent event);
}
#else
typedef u32 RumbleEvent;
u32 smtGetRumble(void);
void smtRumble(RumbleEvent event, u32 level);
#endif
