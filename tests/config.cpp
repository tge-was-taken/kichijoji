#include "bug.h"
#include "play.h"
#include "rumble.h"
#include "config.h"
#include "migrate.h"
#include "settings.h"
#include <doctest.h>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <string_view>
#include <vector>

using namespace smt;

namespace {
std::optional<Config> parse(std::vector<const char *> args) {
    args.insert(args.begin(), "kichijoji");
    return Config::parse({const_cast<char *const *>(args.data()), args.size()});
}

void writeText(const std::string &path, std::string_view text) {
    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    file << text;
}

std::string readText(const std::string &path) {
    std::ifstream file(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(file), {}};
}
}

TEST_CASE("options parse once into Config") {
    const auto config = parse({"--headless", "--frames=120", "--scale=2"});
    REQUIRE(config);
    CHECK(config->headless);
    CHECK(config->frames == 120);
    CHECK(config->display.scale == 2);
    const auto paths = parse({"--disc=d", "--card=c.mcd", "--dump-audio=a.wav"});
    REQUIRE(paths);
    CHECK(paths->disc == "d");
    CHECK(paths->card == "c.mcd");
    CHECK(paths->dumpAudio == "a.wav");
    const auto defaults = parse({});
    REQUIRE(defaults);
    CHECK_FALSE(defaults->headless);
    CHECK(defaults->frames == 0);
    CHECK(std::filesystem::path(defaults->card) == std::filesystem::path("saves") / "memory-card.mcd");
    CHECK(std::filesystem::path(defaults->logDir) == "logs");
    CHECK(parse({"--headless"})->logDir.empty());
    CHECK(parse({"--headless"})->card.empty());
    CHECK(defaults->dumpAudio.empty());
}

TEST_CASE("unknown and malformed options fail") {
    CHECK_FALSE(parse({"--frame=1"}));
    CHECK_FALSE(parse({"--frames=x"}));
    CHECK_FALSE(parse({"--frames=1x"}));
    CHECK_FALSE(parse({"--scale=0"}));
}

TEST_CASE("input script and frame dump lists") {
    const auto config = parse({"--script=scripts/battle.txt", "--dump-frame=68,368,868"});
    REQUIRE(config);
    CHECK(config->script == "scripts/battle.txt");
    CHECK(config->dumpFrames == std::vector<u32>{68, 368, 868});
    const auto one = parse({"--dump-frame=653"});
    REQUIRE(one);
    CHECK(one->dumpFrames == std::vector<u32>{653});
    CHECK(one->script.empty());
    CHECK_FALSE(parse({"--dump-frame="}));
    CHECK_FALSE(parse({"--dump-frame=1,"}));
    CHECK_FALSE(parse({"--dump-frame=1,,2"}));
    CHECK_FALSE(parse({"--dump-frame=0"}));
    CHECK_FALSE(parse({"--dump-frame=5x"}));
    const auto window = parse({"--dump-window=1920x1080"});
    REQUIRE(window);
    CHECK(window->dumpWindow);
    CHECK(window->dumpWindowWidth == 1920);
    CHECK(window->dumpWindowHeight == 1080);
    const auto scaled = parse({"--dump-window"});
    REQUIRE(scaled);
    CHECK(scaled->dumpWindowWidth == 0);
    CHECK_FALSE(parse({"--dump-window=1920"}));
    CHECK_FALSE(parse({"--dump-window=0x1080"}));
}

TEST_CASE("every setting has a label and descriptions") {
    for (const Setting &setting : getSettings()) {
        CAPTURE(std::string_view(setting.key));
        CHECK(findSetting(setting.key) == &setting);
        CHECK_FALSE(std::string_view(setting.label).empty());
        CHECK_FALSE(std::string_view(setting.description).empty());
        CHECK((setting.type == SettingType::choice) == !setting.choices.empty());
        if (setting.type == SettingType::choice)
            CHECK(setting.valueHelp.size() == setting.choices.size());
        // A number's help is per value from 0, so the values below its minimum have none.
        for (u32 value = setting.type == SettingType::number ? setting.minimum : 0; value < setting.valueHelp.size();
             value++)
            CHECK_FALSE(std::string_view(setting.valueHelp[value].en).empty());
        if (setting.type == SettingType::number)
            CHECK(setting.minimum < setting.maximum);
    }
}

TEST_CASE("screen mode and window size auto") {
    Config config;
    const std::string path = "config-test-auto.toml";
    REQUIRE(writeSettingsFile(path, config).empty());
    const std::string text = readText(path);
    CHECK(text.find("\nscreen_mode = \"auto\"\n") != std::string::npos);
    CHECK(text.find("\nscale = \"auto\"\n") != std::string::npos);
    config.display.scale = 4;
    REQUIRE(readSettingsFile(path, config).empty());
    CHECK(config.display.scale == autoScale);
    CHECK(parse({"--display.scale=auto"})->display.scale == autoScale);
    CHECK(resolveScreenMode(ScreenMode::automatic, false) == ScreenMode::borderless);
    CHECK(resolveScreenMode(ScreenMode::automatic, true) == ScreenMode::windowed);
    CHECK(resolveScreenMode(ScreenMode::fullscreen, true) == ScreenMode::fullscreen);
}

TEST_CASE("fps cap: display or a number, stepped through its stops") {
    Config config;
    const std::string path = "config-test-fps.toml";
    REQUIRE(writeSettingsFile(path, config).empty());
    CHECK(readText(path).find("\nfps_cap = \"display\"\n") != std::string::npos);
    std::filesystem::remove(path);
    CHECK(parse({"--display.fps_cap=display"})->display.fpsCap == 0);
    CHECK(parse({"--display.fps_cap=85"})->display.fpsCap == 85);
    CHECK(parse({"--display.fps_cap=10"})->display.fpsCap == minFpsCap);
    const Setting &cap = *findSetting("display.fps_cap");
    CHECK(stepSettingNumber(cap, 0, 1) == 30);
    CHECK(stepSettingNumber(cap, 30, -1) == 0);
    CHECK(stepSettingNumber(cap, 60, 1) == 72);
    CHECK(stepSettingNumber(cap, 72, -1) == 60);
    CHECK(stepSettingNumber(cap, 85, 1) == 90);
    CHECK(stepSettingNumber(cap, 85, -1) == 75);
    CHECK(stepSettingNumber(cap, 360, 1) == 360);
}

TEST_CASE("the settings file round trips") {
    Config config;
    config.display = {.screenMode = ScreenMode::borderless, .scale = 5, .vsync = true, .aspect = Aspect::stretch,
        .integerScale = true};
    config.audio = {.masterVolume = 40, .movieVolume = 70, .muteUnfocused = true, .outputDevice = "USB Audio"};
    config.input.keys[4] = "Space";
    config.input.gamepadButtons[10] = "lefttrigger";
    config.input.confirm = ConfirmButton::cross;
    config.input.stickAsDpad = false;
    config.input.deadZone = 30;
    config.input.rumble = Rumble::on;
    config.input.rumbleStrength = 50;
    config.play = {.battleSpeed = BattleSpeed::max, .textSpeed = TextSpeed::instant,
        .movementSpeed = MovementSpeed::fast, .retryBattle = RetryBattle::on, .saveStates = false,
        .defaultNames = false, .autosave = false, .difficulty = Difficulty::custom, .damageTaken = 50,
        .damageDealt = 150, .expGain = 200, .moneyGain = 125, .encounterRate = 75,
        .expert = true, .fixBreakingBugs = true, .fixBehaviourBugs = false};
    config.input.hotkeyKeys[0] = "F2";
    config.input.hotkeyGamepad[1] = "leftshoulder+start";
    config.display.crtIntensity = 60;
    const std::string path = "config-test-roundtrip.toml";
    REQUIRE(writeSettingsFile(path, config).empty());
    Config read;
    REQUIRE(readSettingsFile(path, read).empty());
    CHECK(formatSettingsFile(read) == formatSettingsFile(config));
    CHECK(read.display.scale == 5);
    CHECK(read.input.keys[4] == "Space");
    CHECK(read.input.rumble == Rumble::on);
    CHECK(read.input.rumbleStrength == 50);
    CHECK(read.play.fixBreakingBugs);
    CHECK_FALSE(read.play.fixBehaviourBugs);
    CHECK(read.input.hotkeyKeys[0] == "F2");
    CHECK(read.input.hotkeyGamepad[1] == "leftshoulder+start");
    CHECK(read.display.crtIntensity == 60);
    CHECK(read.play.battleSpeed == BattleSpeed::max);
    CHECK(read.play.textSpeed == TextSpeed::instant);
    CHECK(read.play.movementSpeed == MovementSpeed::fast);
    CHECK(read.play.retryBattle == RetryBattle::on);
    CHECK_FALSE(read.play.saveStates);
    CHECK_FALSE(read.play.defaultNames);
    CHECK_FALSE(read.play.autosave);
    CHECK(read.play.difficulty == Difficulty::custom);
    CHECK(getDifficultyScales(read.play) == DifficultyScales{50, 150, 200, 125, 75});
    std::filesystem::remove(path);
}

TEST_CASE("settings outside a range clamp and unknown keys are kept") {
    const std::string path = "config-test-unknown.toml";
    writeText(path, "top = 2\n[display]\nscale = 99\nfuture = 1\n[input]\ndead_zone = 0\n[later]\nkey = \"x\"\n");
    Config config;
    REQUIRE(readSettingsFile(path, config).empty());
    CHECK(config.display.scale == 8);
    CHECK(config.input.deadZone == 10);
    CHECK(config.settingsUnknown.find("future = 1") != std::string::npos);
    CHECK(config.settingsUnknown.find("[later]") != std::string::npos);
    REQUIRE(writeSettingsFile(path, config).empty());
    Config again;
    REQUIRE(readSettingsFile(path, again).empty());
    CHECK(again.settingsUnknown == config.settingsUnknown);
    CHECK(again.display.scale == 8);
    CHECK(formatSettingsFile(again) == formatSettingsFile(config));
    writeText(path, "[display]\nscale = \"big\"\n");
    CHECK_FALSE(readSettingsFile(path, config).empty());
    writeText(path, "[display\n");
    CHECK_FALSE(readSettingsFile(path, config).empty());
    const auto broken = parse({"--settings=config-test-unknown.toml"});
    REQUIRE(broken);
    CHECK_FALSE(broken->settingsError.empty());
    CHECK(broken->display.scale == Config().display.scale);
    std::filesystem::remove(path);
}

TEST_CASE("the command line overrides the settings file and is not written") {
    const std::string path = "config-test-command.toml";
    std::filesystem::remove(path);
    const auto config = parse({"--settings=config-test-command.toml", "--display.scale=6", "--input.confirm=cross",
        "--play.fix_behaviour_bugs=false", "--play.battle_speed=skip", "--play.text_speed=fast",
        "--play.movement_speed=fast", "--play.retry_battle=on", "--play.save_states=false",
        "--play.autosave=false", "--play.default_names=false"});
    REQUIRE(config);
    CHECK(config->play.battleSpeed == BattleSpeed::skip);
    CHECK(config->play.textSpeed == TextSpeed::fast);
    CHECK(config->play.movementSpeed == MovementSpeed::fast);
    CHECK(config->play.retryBattle == RetryBattle::on);
    CHECK_FALSE(config->play.saveStates);
    CHECK_FALSE(config->play.autosave);
    CHECK_FALSE(config->play.defaultNames);
    CHECK(config->display.scale == 6);
    CHECK(config->input.confirm == ConfirmButton::cross);
    CHECK(config->play.fixBreakingBugs);
    CHECK_FALSE(config->play.fixBehaviourBugs);
    REQUIRE(createSettingsFile(config->settingsFile).empty());
    const auto written = parse({"--settings=config-test-command.toml"});
    REQUIRE(written);
    CHECK(written->display.scale == autoScale);
    CHECK(written->display.screenMode == ScreenMode::automatic);
    CHECK(written->input.confirm == ConfirmButton::circle);
    writeText(path, "[display]\nscale = 4\nvsync = true\n");
    REQUIRE(createSettingsFile(path).empty());
    const auto file = parse({"--settings=config-test-command.toml", "--scale=2"});
    REQUIRE(file);
    CHECK(file->display.scale == 2);
    CHECK(file->display.vsync);
    CHECK_FALSE(parse({"--display.nothing=1"}));
    CHECK_FALSE(parse({"--display.scale=x"}));
    CHECK_FALSE(parse({"--input.confirm=square"}));
    CHECK_FALSE(parse({"--display.vsync=yes"}));
    std::filesystem::remove(path);
}

TEST_CASE("headless runs ignore settings.toml beside the executable") {
    const std::filesystem::path dir = "config-test-exe";
    std::filesystem::create_directories(dir);
    writeText((dir / "settings.toml").string(), "[display]\nscale = 5\n");
    const std::string exe = (dir / "kichijoji").string();
    const auto parseIn = [&](std::vector<const char *> args) {
        args.insert(args.begin(), exe.c_str());
        return Config::parse({const_cast<char *const *>(args.data()), args.size()});
    };
    const auto headless = parseIn({"--headless"});
    REQUIRE(headless);
    CHECK(headless->settingsFile.empty());
    CHECK(headless->display.scale == autoScale);
    const auto windowed = parseIn({"--card=config-test.mcd"});
    REQUIRE(windowed);
    CHECK(std::filesystem::path(windowed->settingsFile) == dir / "settings.toml");
    CHECK(windowed->display.scale == 5);
    std::filesystem::remove_all(dir);
}

#ifndef _WIN32
TEST_CASE("an AppImage keeps the user's files in the XDG folders and does not update") {
    setenv("APPIMAGE", "/games/kichijoji.AppImage", 1);
    setenv("XDG_DATA_HOME", "/x/data", 1);
    setenv("XDG_CONFIG_HOME", "/x/config", 1);
    setenv("XDG_STATE_HOME", "/x/state", 1);
    const auto config = parse({"--online.auto_update=true"});
    for (const char *variable : {"APPIMAGE", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME"})
        unsetenv(variable);
    REQUIRE(config);
    CHECK(config->appImage);
    CHECK(config->exeDir == "/games");
    CHECK(config->disc == "/x/data/kichijoji/data");
    CHECK(config->card == "/x/data/kichijoji/saves/memory-card.mcd");
    CHECK(config->settingsFile == "/x/config/kichijoji/settings.toml");
    CHECK(config->logDir == "/x/state/kichijoji/logs");
    CHECK_FALSE(config->online.autoUpdate);
    CHECK_FALSE(parse({})->appImage);
}
#endif

TEST_CASE("first start moves the smt1 folders and files to the new names, never overwriting") {
    const std::filesystem::path root = "config-test-migrate";
    std::filesystem::remove_all(root);
    const DataFolders old{root / "data/smt1", root / "config/smt1", root / "state/smt1"};
    const DataFolders folders{root / "data/kichijoji", root / "config/kichijoji", root / "state/kichijoji"};
    for (const std::filesystem::path &dir : {old.data / "saves/backup", old.config, old.state / "logs"})
        std::filesystem::create_directories(dir);
    for (const char *file : {"saves/smt1.mcd", "saves/smt1.auto", "saves/smt1.state", "saves/backup/smt1.1.mcd", "data/SLPS_031.70"}) {
        std::filesystem::create_directories((old.data / file).parent_path());
        writeText((old.data / file).string(), file);
    }
    writeText((old.config / "smt1.toml").string(), "old");
    writeText((old.state / "logs/smt1.log").string(), "log");
    writeText((old.state / "logs/smt1.2.log").string(), "log 2");
    const std::string line = migrateOldData(old, folders);
    CHECK(line.starts_with("moved 10 old files and folders"));
    CHECK_FALSE(std::filesystem::exists(old.data));
    CHECK(readText((folders.data / "saves/memory-card.mcd").string()) == "saves/smt1.mcd");
    CHECK(readText((folders.data / "saves/autosave.auto").string()) == "saves/smt1.auto");
    CHECK(readText((folders.data / "saves/savestate.state").string()) == "saves/smt1.state");
    CHECK(readText((folders.data / "saves/backup/memory-card.1.mcd").string()) == "saves/backup/smt1.1.mcd");
    CHECK(std::filesystem::exists(folders.data / "data/SLPS_031.70"));
    CHECK(readText((folders.config / "settings.toml").string()) == "old");
    CHECK(readText((folders.state / "logs/kichijoji.log").string()) == "log");
    CHECK(readText((folders.state / "logs/kichijoji.2.log").string()) == "log 2");
    CHECK(migrateOldData(old, folders).empty());

    // A new folder that exists stays; the old one keeps its files, renamed in place, and nothing is overwritten.
    std::filesystem::create_directories(old.config);
    writeText((old.config / "smt1.toml").string(), "older");
    writeText((folders.config / "smt1.toml").string(), "stale");
    CHECK(migrateOldData(old, folders).starts_with("moved 1 old files"));
    CHECK(readText((old.config / "settings.toml").string()) == "older");
    CHECK(readText((folders.config / "settings.toml").string()) == "old");
    CHECK(std::filesystem::exists(folders.config / "smt1.toml"));

    // Beside the executable the folders are the same: only the files are renamed.
    const DataFolders exe{root / "exe", root / "exe", root / "exe"};
    std::filesystem::create_directories(exe.data / "saves");
    writeText((exe.data / "smt1.toml").string(), "exe");
    writeText((exe.data / "smt1.mcd").string(), "card");
    CHECK(migrateOldData(exe, exe).starts_with("moved 2 old files"));
    CHECK(readText((exe.config / "settings.toml").string()) == "exe");
    CHECK(readText((exe.data / "saves/memory-card.mcd").string()) == "card");
    std::filesystem::remove_all(root);
}

TEST_CASE("migration merges into existing new folders per file and drops old locks") {
    const std::filesystem::path root = "config-test-merge";
    std::filesystem::remove_all(root);
    const DataFolders old{root / "data/smt1", root / "config/smt1", root / "state/smt1"};
    const DataFolders folders{root / "data/kichijoji", root / "config/kichijoji", root / "state/kichijoji"};
    for (const std::filesystem::path &dir : {old.data / "saves", old.data / "data", folders.data / "data", folders.data / "saves"})
        std::filesystem::create_directories(dir);
    writeText((old.data / "saves/smt1.mcd").string(), "old card");
    writeText((old.data / "saves/smt1.auto").string(), "old auto");
    writeText((old.data / "data/SLPS_031.70").string(), "old disc");
    writeText((old.data / "data/other").string(), "old other");
    writeText((folders.data / "data/SLPS_031.70").string(), "new disc");
    writeText((folders.data / "saves/memory-card.mcd").string(), "new card");
    for (const char *lock : {"smt1.mcd.lock", "smt1.auto.lock", "smt1.state.lock"})
        writeText((old.data / "saves" / lock).string(), "");
    const std::string line = migrateOldData(old, folders);
    CHECK(line.find("kept 2 that already exist") != std::string::npos);
    CHECK(readText((folders.data / "saves/memory-card.mcd").string()) == "new card");
    CHECK(readText((folders.data / "saves/autosave.auto").string()) == "old auto");
    CHECK(readText((folders.data / "data/SLPS_031.70").string()) == "new disc");
    CHECK(readText((folders.data / "data/other").string()) == "old other");
    CHECK(readText((old.data / "saves/memory-card.mcd").string()) == "old card");
    CHECK(readText((old.data / "data/SLPS_031.70").string()) == "old disc");
    for (const char *lock : {"smt1.mcd.lock", "smt1.auto.lock", "smt1.state.lock"}) {
        CHECK_FALSE(std::filesystem::exists(old.data / "saves" / lock));
        CHECK_FALSE(std::filesystem::exists(folders.data / "saves" / lock));
    }
    std::filesystem::remove_all(root);
}

#ifndef _WIN32
TEST_CASE("a headless start migrates before anything creates the new folders") {
    const std::filesystem::path root = std::filesystem::absolute("config-test-headless");
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "data/smt1/saves");
    writeText((root / "data/smt1/saves/smt1.mcd").string(), "card");
    setenv("APPIMAGE", "/games/kichijoji.AppImage", 1);
    setenv("XDG_DATA_HOME", (root / "data").c_str(), 1);
    setenv("XDG_CONFIG_HOME", (root / "config").c_str(), 1);
    setenv("XDG_STATE_HOME", (root / "state").c_str(), 1);
    const auto config = parse({"--headless"});
    for (const char *variable : {"APPIMAGE", "XDG_DATA_HOME", "XDG_CONFIG_HOME", "XDG_STATE_HOME"})
        unsetenv(variable);
    REQUIRE(config);
    CHECK(config->headless);
    CHECK_FALSE(config->migrated.empty());
    CHECK(readText((root / "data/kichijoji/saves/memory-card.mcd").string()) == "card");
    CHECK_FALSE(std::filesystem::exists(root / "data/smt1"));
    std::filesystem::remove_all(root);
}
#endif

TEST_CASE("presets: vanilla+ by default, original headless or by --preset") {
    const Config defaults;
    CHECK(findPreset(defaults) == Preset::vanillaPlus);
    CHECK(defaults.display.vsync);
    CHECK(defaults.input.rumble == Rumble::on);
    CHECK(defaults.play.saveStates);
    CHECK(defaults.play.autosave);
    CHECK(defaults.play.defaultNames);
    CHECK(defaults.play.fixBreakingBugs);
    CHECK(defaults.play.fixBehaviourBugs);
    CHECK_FALSE(defaults.display.integerScale);
    const auto headless = parse({"--headless"});
    REQUIRE(headless);
    CHECK(findPreset(*headless) == Preset::original);
    CHECK_FALSE(headless->display.vsync);
    CHECK(headless->input.rumble == Rumble::off);
    CHECK_FALSE(headless->play.saveStates);
    CHECK_FALSE(headless->play.autosave);
    CHECK_FALSE(headless->play.defaultNames);
    CHECK_FALSE(headless->play.fixBreakingBugs);
    CHECK_FALSE(headless->play.fixBehaviourBugs);
    const auto plus = parse({"--headless", "--preset=vanilla+", "--play.save_states=false"});
    REQUIRE(plus);
    CHECK(plus->play.fixBehaviourBugs);
    CHECK_FALSE(plus->play.saveStates);
    CHECK_FALSE(findPreset(*plus));
    const auto original = parse({"--preset=original", "--settings=config-test-none.toml"});
    REQUIRE(original);
    CHECK(findPreset(*original) == Preset::original);
    CHECK_FALSE(parse({"--preset=hard"}));
    Config config;
    applyPreset(config, Preset::original);
    CHECK(config.render.wideFov == 100u);
    CHECK(config.language.text == defaults.language.text);
    CHECK(config.display.scale == defaults.display.scale);
    applyPreset(config, Preset::vanillaPlus);
    CHECK(findPreset(config) == Preset::vanillaPlus);
}

TEST_CASE("battle, text and movement speed and retry battle switch") {
    applyPlaySettings({.battleSpeed = BattleSpeed::fast, .textSpeed = TextSpeed::instant,
        .movementSpeed = MovementSpeed::fast, .retryBattle = RetryBattle::on, .saveStates = true,
        .defaultNames = false, .autosave = false});
    CHECK(smtGetBattleSpeed() == BATTLE_SPEED_FAST);
    CHECK(smtGetTextSpeed() == TEXT_SPEED_INSTANT);
    CHECK(smtGetMovementSpeed() == MOVEMENT_SPEED_FAST);
    CHECK(smtGetRetryBattle() == RETRY_BATTLE_ON);
    CHECK(areSaveStatesOn());
    CHECK_FALSE(smtGetAutosave());
    CHECK_FALSE(smtGetDefaultNames());
    applyPlaySettings({});
    CHECK(smtGetBattleSpeed() == BATTLE_SPEED_STANDARD);
    CHECK(smtGetTextSpeed() == TEXT_SPEED_NORMAL);
    CHECK(smtGetMovementSpeed() == MOVEMENT_SPEED_STANDARD);
    CHECK(smtGetRetryBattle() == RETRY_BATTLE_OFF);
    CHECK(areSaveStatesOn());
    CHECK(smtGetAutosave());
    CHECK(smtGetDefaultNames());
    applyPlaySettings({.saveStates = false});
    CHECK_FALSE(areSaveStatesOn());
}

TEST_CASE("rumble switches and scales with the strength setting") {
    CHECK(smtGetRumble() == RUMBLE_OFF);
    InputSettings input;
    input.rumble = Rumble::on;
    input.rumbleStrength = 50;
    applyRumbleSettings(input);
    CHECK(smtGetRumble() == RUMBLE_ON);
    CHECK(getRumbleStrength() == 50);
    input = {};
    input.rumble = Rumble::off;
    applyRumbleSettings(input);
    CHECK(smtGetRumble() == RUMBLE_OFF);
    CHECK(getRumbleStrength() == 100);
    const RumbleRequest full = makeRumbleRequest(RumbleEvent::demonDeath, 100, 100);
    const RumbleRequest half = makeRumbleRequest(RumbleEvent::demonDeath, 100, 50);
    CHECK(full.low == 45056);
    CHECK(half.low == full.low / 2);
    CHECK(half.high == full.high / 2);
    CHECK(half.milliseconds == full.milliseconds);
    const RumbleRequest none = makeRumbleRequest(RumbleEvent::critical, 100, 0);
    CHECK(none.low == 0);
    CHECK(none.high == 0);
    CHECK(makeRumbleRequest(RumbleEvent::partyHit, 50, 100).low < makeRumbleRequest(RumbleEvent::partyHit, 100, 100).low);
}

TEST_CASE("bug switches fix each category") {
    applyBugSettings({.fixBreakingBugs = false, .fixBehaviourBugs = false});
    for (u32 id = 0; id < BUG_COUNT; id++)
        CHECK_FALSE(smtIsBugFixed(id));
    applyBugSettings(Config().play);
    for (u32 id = 0; id < BUG_COUNT; id++) {
        CAPTURE(bugEntries[id].id);
        CHECK(static_cast<bool>(smtIsBugFixed(id)) == bugEntries[id].hasFix);
    }
    for (const bool breaking : {true, false}) {
        applyBugSettings({.fixBreakingBugs = breaking, .fixBehaviourBugs = !breaking});
        for (u32 id = 0; id < BUG_COUNT; id++) {
            CAPTURE(bugEntries[id].id);
            CHECK(static_cast<bool>(smtIsBugFixed(id)) == (bugEntries[id].hasFix && bugEntries[id].breaking == breaking));
        }
    }
    applyBugSettings({.fixBreakingBugs = true, .fixBehaviourBugs = false});
    CHECK(smtIsBugFixed(BUG_evtTypeDrawModeUnreserved));
    applyBugSettings({.fixBreakingBugs = false, .fixBehaviourBugs = false});
}

TEST_CASE("difficulty presets and custom scales") {
    PlaySettings play;
    play.damageTaken = 200;
    play.damageDealt = 70;
    play.expGain = 50;
    play.moneyGain = 60;
    play.encounterRate = 190;
    CHECK(getDifficultyScales(play) == DifficultyScales{100, 100, 100, 100, 100});
    play.difficulty = Difficulty::easy;
    CHECK(getDifficultyScales(play) == DifficultyScales{75, 125, 150, 150, 75});
    play.difficulty = Difficulty::expert;
    CHECK(getDifficultyScales(play) == DifficultyScales{100, 100, 100, 100, 100});
    play.difficulty = Difficulty::custom;
    CHECK(getDifficultyScales(play) == DifficultyScales{200, 70, 50, 60, 190});
    applyPlaySettings(play);
    CHECK(smtGetExpertMode() == 0);
    play.expert = true;
    applyPlaySettings(play);
    CHECK(smtGetExpertMode() == 1);
    play.difficulty = Difficulty::easy;
    applyPlaySettings(play);
    CHECK(smtGetExpertMode() == 0);
    play.difficulty = Difficulty::expert;
    play.expert = false;
    applyPlaySettings(play);
    CHECK(smtGetExpertMode() == 1);
    play.difficulty = Difficulty::custom;
    play.expert = true;
    applyPlaySettings(play);
    CHECK(smtGetDifficulty() == DIFFICULTY_CUSTOM);
    CHECK(smtGetDamageTakenScale() == 200);
    CHECK(smtGetDamageDealtScale() == 70);
    CHECK(smtGetExpGainScale() == 50);
    CHECK(smtGetMoneyGainScale() == 60);
    CHECK(smtGetEncounterRateScale() == 190);
    applyPlaySettings(Config().play);
    CHECK(smtGetExpertMode() == 0);
    CHECK(smtGetDifficulty() == DIFFICULTY_NORMAL);
    CHECK(smtGetDamageTakenScale() == 100);
    CHECK(smtGetDamageDealtScale() == 100);
    CHECK(smtGetEncounterRateScale() == 100);
}

TEST_CASE("difficulty scales round to nearest and keep a positive value") {
    CHECK(smtScalePercent(40, 100) == 40);
    CHECK(smtScalePercent(40, 150) == 60);
    CHECK(smtScalePercent(4, 75) == 3);
    CHECK(smtScalePercent(3, 50) == 2);
    CHECK(smtScalePercent(1, 50) == 1);
    CHECK(smtScalePercent(0, 200) == 0);
    CHECK(smtScalePercent(-3, 50) == -2);
    CHECK(smtScalePercent(37, 75) == 28);
    CHECK(smtScalePercent(smtScalePercent(37, 75), 75) == 21);
    CHECK(smtScalePercent(9999999, 200) == 19999998);
}

TEST_CASE("difficulty scales outside 50-200 clamp") {
    const std::string path = "config-test-difficulty.toml";
    writeText(path, "[play]\ndifficulty = \"custom\"\ndamage_taken = 10\nexp_gain = 500\n");
    Config config;
    REQUIRE(readSettingsFile(path, config).empty());
    CHECK(config.play.difficulty == Difficulty::custom);
    CHECK(config.play.damageTaken == 50);
    CHECK(config.play.expGain == 200);
    CHECK_FALSE(parse({"--play.difficulty=hard"}));
    std::filesystem::remove(path);
}

// The title draws the version as rectangles, so a headless dump must not depend on the build's version.
TEST_CASE("the version text is fixed in headless runs") {
    setFixedVersion(true);
    CHECK(std::string(smtGetVersionText()) == "0.0.0");
    setFixedVersion(false);
    CHECK(std::string(smtGetVersionText()) != "0.0.0");
}

TEST_CASE("render auto settings resolve from the window and display") {
    CHECK(getResolvedWidescreen(Widescreen::automatic, 4.0 / 3.0) == Widescreen::off);
    CHECK(getResolvedWidescreen(Widescreen::automatic, 5.0 / 4.0) == Widescreen::off);
    CHECK(getResolvedWidescreen(Widescreen::automatic, 16.0 / 10.0) == Widescreen::wide16x9);
    CHECK(getResolvedWidescreen(Widescreen::automatic, 3840.0 / 2160.0) == Widescreen::wide16x9);
    CHECK(getResolvedWidescreen(Widescreen::automatic, 3440.0 / 1440.0) == Widescreen::wide21x9);
    CHECK(getResolvedWidescreen(Widescreen::wide21x9, 4.0 / 3.0) == Widescreen::wide21x9);
    CHECK(getResolvedInternalScale(autoInternalScale, 2160) == 8);
    CHECK(getResolvedInternalScale(autoInternalScale, 1439) == 6);
    CHECK(getResolvedInternalScale(autoInternalScale, 1080) == 5);
    CHECK(getResolvedInternalScale(autoInternalScale, 0) == 1);
    CHECK(getResolvedInternalScale(3, 2160) == 3);
}
