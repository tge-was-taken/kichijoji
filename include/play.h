#pragma once
/* Play settings the game code reads (docs/settings.md). C units include a2c.h first. */

/* Battle speed values, in the order of smt::BattleSpeed. */
#define BATTLE_SPEED_STANDARD 0
#define BATTLE_SPEED_FAST 1
#define BATTLE_SPEED_MAX 2
#define BATTLE_SPEED_SKIP 3

/* Text speed values, in the order of smt::TextSpeed. */
#define TEXT_SPEED_NORMAL 0
#define TEXT_SPEED_FAST 1
#define TEXT_SPEED_INSTANT 2

/* Movement speed values, in the order of smt::MovementSpeed. */
#define MOVEMENT_SPEED_STANDARD 0
#define MOVEMENT_SPEED_FAST 1

/* Retry battle values, in the order of smt::RetryBattle. */
#define RETRY_BATTLE_OFF 0
#define RETRY_BATTLE_ON 1

/* Difficulty values, in the order of smt::Difficulty. */
#define DIFFICULTY_EASY 0
#define DIFFICULTY_NORMAL 1
#define DIFFICULTY_EXPERT 2
#define DIFFICULTY_CUSTOM 3

/* smtGetShownInset axes. */
#define SHOWN_AXIS_X 0
#define SHOWN_AXIS_Y 1

#ifdef __cplusplus
#include "types.h"
extern "C" smt::u32 smtGetBattleSpeed(void);
extern "C" smt::u32 smtGetTextSpeed(void);
extern "C" smt::u32 smtGetMovementSpeed(void);
extern "C" smt::u32 smtGetRetryBattle(void);
extern "C" smt::u32 smtGetDifficulty(void);
extern "C" smt::u32 smtGetExpertMode(void);
extern "C" smt::u32 smtGetDamageTakenScale(void);
extern "C" smt::u32 smtGetDamageDealtScale(void);
extern "C" smt::u32 smtGetExpGainScale(void);
extern "C" smt::u32 smtGetMoneyGainScale(void);
extern "C" smt::u32 smtGetEncounterRateScale(void);
extern "C" smt::u32 smtGetAutosave(void);
extern "C" smt::u32 smtGetDefaultNames(void);
extern "C" smt::u32 smtGetShownInset(smt::u32 axis);
extern "C" const char *smtGetVersionText(void);
extern "C" smt::s32 smtScalePercent(smt::s32 value, smt::u32 percent);
namespace smt {
struct PlaySettings;
/// Percent of the PS1's values that difficulty applies.
struct DifficultyScales {
    u32 damageTaken, damageDealt, expGain, moneyGain, encounterRate;
    bool operator==(const DifficultyScales &) const = default;
};
/// The preset's scales, or the custom ones.
DifficultyScales getDifficultyScales(const PlaySettings &play);
/// Sets the play settings the game code reads; any thread.
void applyPlaySettings(const PlaySettings &play);
enum class OverscanCrop : u8;
/// Sets the edges display.overscan_crop hides, where the port's texts keep clear of; any thread.
void applyOverscanCrop(OverscanCrop crop);
/// display.overscan_crop as last applied; any thread.
OverscanCrop getOverscanCrop();
/* Headless runs show a fixed version text on the title. */
void setFixedVersion(bool fixed);
/// play.save_states as last applied.
bool areSaveStatesOn();
}
#else
typedef u32 BattleSpeed;
BattleSpeed smtGetBattleSpeed(void);
typedef u32 TextSpeed;
TextSpeed smtGetTextSpeed(void);
typedef u32 MovementSpeed;
MovementSpeed smtGetMovementSpeed(void);
typedef u32 RetryBattle;
RetryBattle smtGetRetryBattle(void);
typedef u32 Difficulty;
Difficulty smtGetDifficulty(void);
u32 smtGetExpertMode(void);
u32 smtGetDamageTakenScale(void);
u32 smtGetDamageDealtScale(void);
u32 smtGetExpGainScale(void);
u32 smtGetMoneyGainScale(void);
u32 smtGetEncounterRateScale(void);
/* play.autosave: 1 on. */
u32 smtGetAutosave(void);
/* play.default_names: 1 on. */
u32 smtGetDefaultNames(void);
/* Pixels display.overscan_crop hides at each edge of the axis. */
u32 smtGetShownInset(u32 axis);
/* The version the title shows: a fixed text in headless runs, so dumps do not depend on the build. */
const char *smtGetVersionText(void);
/* value * percent / 100, rounded to nearest; a positive value stays at least 1. */
s32 smtScalePercent(s32 value, u32 percent);
#endif
