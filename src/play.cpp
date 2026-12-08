#include "play.h"
#include "config.h"
#include "display.h"
#include "version.h"
#include <atomic>

namespace smt {
static_assert(static_cast<u32>(BattleSpeed::standard) == BATTLE_SPEED_STANDARD &&
    static_cast<u32>(BattleSpeed::fast) == BATTLE_SPEED_FAST && static_cast<u32>(BattleSpeed::max) == BATTLE_SPEED_MAX &&
    static_cast<u32>(BattleSpeed::skip) == BATTLE_SPEED_SKIP);
static_assert(static_cast<u32>(TextSpeed::normal) == TEXT_SPEED_NORMAL &&
    static_cast<u32>(TextSpeed::fast) == TEXT_SPEED_FAST && static_cast<u32>(TextSpeed::instant) == TEXT_SPEED_INSTANT);
static_assert(static_cast<u32>(MovementSpeed::standard) == MOVEMENT_SPEED_STANDARD &&
    static_cast<u32>(MovementSpeed::fast) == MOVEMENT_SPEED_FAST);
static_assert(static_cast<u32>(RetryBattle::off) == RETRY_BATTLE_OFF && static_cast<u32>(RetryBattle::on) == RETRY_BATTLE_ON);
static_assert(static_cast<u32>(Difficulty::easy) == DIFFICULTY_EASY &&
    static_cast<u32>(Difficulty::normal) == DIFFICULTY_NORMAL &&
    static_cast<u32>(Difficulty::expert) == DIFFICULTY_EXPERT &&
    static_cast<u32>(Difficulty::custom) == DIFFICULTY_CUSTOM);

namespace {
constexpr DifficultyScales psScales = {100, 100, 100, 100, 100};
constexpr DifficultyScales easyScales = {75, 125, 150, 150, 75};
}

DifficultyScales getDifficultyScales(const PlaySettings &play) {
    switch (play.difficulty) {
    case Difficulty::easy:
        return easyScales;
    case Difficulty::custom:
        return {play.damageTaken, play.damageDealt, play.expGain, play.moneyGain, play.encounterRate};
    default:
        return psScales;
    }
}

namespace {
// Set from the settings on the window thread, read by game code on the game thread.
std::atomic<u32> battleSpeed{BATTLE_SPEED_STANDARD};
std::atomic<u32> textSpeed{TEXT_SPEED_NORMAL};
std::atomic<u32> movementSpeed{MOVEMENT_SPEED_STANDARD};
std::atomic<u32> retryBattle{RETRY_BATTLE_OFF};
std::atomic<bool> saveStates{false};
std::atomic<bool> autosave{false};
std::atomic<bool> defaultNames{false};
std::atomic<u32> difficulty{DIFFICULTY_NORMAL};
std::atomic<u32> expertMode{0};
std::atomic<u32> damageTaken{100}, damageDealt{100}, expGain{100}, moneyGain{100}, encounterRate{100};
std::atomic<u32> shownInsetX{0}, shownInsetY{0};
std::atomic<OverscanCrop> overscanCrop{OverscanCrop::none};
std::atomic<bool> fixedVersion{false};
}

void setFixedVersion(bool fixed) { fixedVersion.store(fixed, std::memory_order_relaxed); }

void applyOverscanCrop(OverscanCrop crop) {
    overscanCrop.store(crop, std::memory_order_relaxed);
    const bool safe = crop == OverscanCrop::safeArea;
    shownInsetX.store(safe ? (screenWidth - safeAreaWidth) / 2 : 0, std::memory_order_relaxed);
    shownInsetY.store(safe ? (screenHeight - safeAreaHeight) / 2 : 0, std::memory_order_relaxed);
}

OverscanCrop getOverscanCrop() { return overscanCrop.load(std::memory_order_relaxed); }

void applyPlaySettings(const PlaySettings &play) {
    battleSpeed.store(static_cast<u32>(play.battleSpeed), std::memory_order_relaxed);
    textSpeed.store(static_cast<u32>(play.textSpeed), std::memory_order_relaxed);
    movementSpeed.store(static_cast<u32>(play.movementSpeed), std::memory_order_relaxed);
    retryBattle.store(static_cast<u32>(play.retryBattle), std::memory_order_relaxed);
    saveStates.store(play.saveStates, std::memory_order_relaxed);
    autosave.store(play.autosave, std::memory_order_relaxed);
    defaultNames.store(play.defaultNames, std::memory_order_relaxed);
    const DifficultyScales scales = getDifficultyScales(play);
    damageTaken.store(scales.damageTaken, std::memory_order_relaxed);
    damageDealt.store(scales.damageDealt, std::memory_order_relaxed);
    expGain.store(scales.expGain, std::memory_order_relaxed);
    moneyGain.store(scales.moneyGain, std::memory_order_relaxed);
    encounterRate.store(scales.encounterRate, std::memory_order_relaxed);
    difficulty.store(static_cast<u32>(play.difficulty), std::memory_order_relaxed);
    const bool expert = play.difficulty == Difficulty::expert || (play.difficulty == Difficulty::custom && play.expert);
    expertMode.store(expert, std::memory_order_relaxed);
}

bool areSaveStatesOn() { return saveStates.load(std::memory_order_relaxed); }
}

extern "C" smt::u32 smtGetAutosave(void) {
    return smt::autosave.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetDefaultNames(void) {
    return smt::defaultNames.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetBattleSpeed(void) {
    return smt::battleSpeed.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetTextSpeed(void) {
    return smt::textSpeed.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetMovementSpeed(void) {
    return smt::movementSpeed.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetRetryBattle(void) {
    return smt::retryBattle.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetDifficulty(void) {
    return smt::difficulty.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetExpertMode(void) {
    return smt::expertMode.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetDamageTakenScale(void) {
    return smt::damageTaken.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetDamageDealtScale(void) {
    return smt::damageDealt.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetExpGainScale(void) {
    return smt::expGain.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetMoneyGainScale(void) {
    return smt::moneyGain.load(std::memory_order_relaxed);
}

extern "C" smt::u32 smtGetEncounterRateScale(void) {
    return smt::encounterRate.load(std::memory_order_relaxed);
}

extern "C" smt::s32 smtScalePercent(smt::s32 value, smt::u32 percent) {
    const smt::s64 product = static_cast<smt::s64>(value) * percent;
    const smt::s64 scaled = (product >= 0 ? product + 50 : product - 50) / 100;
    return value > 0 && scaled < 1 ? 1 : static_cast<smt::s32>(scaled);
}

extern "C" const char *smtGetVersionText(void) {
    return smt::fixedVersion.load(std::memory_order_relaxed) ? "0.0.0" : smtVersion;
}

extern "C" smt::u32 smtGetShownInset(smt::u32 axis) {
    return (axis == SHOWN_AXIS_X ? smt::shownInsetX : smt::shownInsetY).load(std::memory_order_relaxed);
}
