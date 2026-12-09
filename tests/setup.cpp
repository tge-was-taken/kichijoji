#include "setup.h"
#include "settings.h"
#include "sha256.h"
#include "ui.h"
#include <RmlUi/Core.h>
#include <SDL3/SDL.h>
#include <doctest.h>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>

using namespace smt;

namespace {
SDL_Event makeKey(SDL_Keycode key) {
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = key;
    return event;
}

// The pixels with this RGB value.
s32 countColor(const std::vector<u32> &pixels, u8 r, u8 g, u8 b) {
    const u32 rgb = r | g << 8 | b << 16;
    return static_cast<s32>(std::ranges::count_if(pixels, [&](u32 pixel) { return (pixel & 0xFFFFFF) == rgb; }));
}
}

namespace {
const std::string incomplete = "The game files are incomplete. Choose your disc again.";

void writeText(const std::filesystem::path &path, const std::string &text) {
    std::ofstream(path, std::ios::binary | std::ios::trunc) << text;
}

// A disc folder with two files and their manifest, and an empty folder as the executable's (no image to set up from).
Config makeDisc(const char *name) {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / name;
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "disc");
    std::filesystem::create_directories(root / "exe");
    std::string manifest = "file\tlba\tsize\tsha256\tsector\n";
    for (const auto &[file, text] : {std::pair{"A.BIN", std::string(3000, 'a')}, std::pair{"B.BIN", std::string("bbbb")}}) {
        writeText(root / "disc" / file, text);
        manifest += std::string(file) + "\t24\t" + std::to_string(text.size()) + "\t" +
            getSha256({reinterpret_cast<const u8 *>(text.data()), text.size()}) + "\t2048\n";
    }
    writeText(root / "disc" / "manifest.tsv", manifest);
    Config config;
    config.disc = (root / "disc").string();
    config.exeDir = (root / "exe").string();
    return config;
}
}

TEST_CASE("a damaged install falls back to setup") {
    const Config config = makeDisc("kichijoji-setup-damaged");
    const std::filesystem::path disc = config.disc;
    REQUIRE(prepareDisc(config).empty());
    SUBCASE("a missing file") {
        std::filesystem::remove(disc / "B.BIN");
        CHECK(prepareDisc(config) == incomplete);
    }
    SUBCASE("a modded file of another size and content is kept") {
        writeText(disc / "A.BIN", "modded");
        CHECK(prepareDisc(config).empty());
    }
    SUBCASE("an interrupted setup: files without the manifest") {
        std::filesystem::remove(disc / "manifest.tsv");
        CHECK(prepareDisc(config) == incomplete);
    }
    SUBCASE("a setup interrupted before any file") {
        std::filesystem::remove_all(disc);
        saveSetupInput(disc, {"disc.cue", {}});
        CHECK(prepareDisc(config) == incomplete);
    }
    SUBCASE("an empty folder is not set up yet") {
        std::filesystem::remove_all(disc);
        std::filesystem::create_directories(disc);
        CHECK(prepareDisc(config).starts_with("The game files are not set up."));
    }
    std::filesystem::remove_all(disc.parent_path());
}

TEST_CASE("setup remembers its input, and a failed setup removes nothing else") {
    const Config config = makeDisc("kichijoji-setup-input");
    const std::filesystem::path disc = config.disc, root = disc.parent_path();
    CHECK(loadSetupInput(disc).image.empty());
    writeText(root / "bad.bin", std::string(64 * 1024, 'x'));
    writeText(disc / "save.mcd", "save");
    CHECK(runSetup({root / "bad.bin", root / u8"Patch Ü.xdelta"}, disc).starts_with("Can't read"));
    const SetupInput input = loadSetupInput(disc);
    CHECK(input.image == std::filesystem::absolute(root / "bad.bin"));
    CHECK(input.patch == std::filesystem::absolute(root / u8"Patch Ü.xdelta"));
    CHECK(std::filesystem::exists(disc / "save.mcd"));
    std::filesystem::remove_all(root);
}

TEST_CASE("setup rows wrap around") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {}, "", "disc");
    CHECK(screen.state.row == SetupRow::start);
    screen.handleEvent(makeKey(SDLK_DOWN));
    CHECK(screen.state.row == SetupRow::quit);
    screen.handleEvent(makeKey(SDLK_DOWN));
    CHECK(screen.state.row == SetupRow::image);
    screen.handleEvent(makeKey(SDLK_UP));
    CHECK(screen.state.row == SetupRow::quit);
    screen.handleEvent(makeKey(SDLK_RETURN));
    CHECK(screen.ready == false);
}

TEST_CASE("dialog buttons answer by key, and one can keep it open") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    std::vector<s32> pressed;
    DialogScreen dialog(ui, {"Title", "Text", {"First", "Copy", "Last"}, 0, [&](s32 button) {
        pressed.push_back(button);
        return button != 1;
    }});
    ui.draw();
    dialog.handleEvent(makeKey(SDLK_DOWN));
    CHECK(dialog.focused == 1);
    dialog.handleEvent(makeKey(SDLK_RETURN));
    CHECK(!dialog.choice);
    dialog.handleEvent(makeKey(SDLK_DOWN));
    dialog.handleEvent(makeKey(SDLK_RETURN));
    CHECK(dialog.choice == 2);
    CHECK(pressed == std::vector<s32>{1, 2});
}

TEST_CASE("Esc answers a dialog with its cancel button") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    DialogScreen dialog(ui, {"Title", "Text", {"Restart now", "Later"}, 1, {}});
    dialog.handleEvent(makeKey(SDLK_ESCAPE));
    CHECK(dialog.choice == 1);
}

TEST_CASE("a dialog over the setup screen takes the input until it closes") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {}, "", "disc");
    screen.dialog = std::make_unique<DialogScreen>(ui, Dialog{"Setup", "No space", {"OK"}, 0, {}});
    screen.handleEvent(makeKey(SDLK_DOWN));
    CHECK(screen.state.row == SetupRow::start);
    screen.handleEvent(makeKey(SDLK_RETURN));
    CHECK(!screen.dialog);
    screen.handleEvent(makeKey(SDLK_DOWN));
    CHECK(screen.state.row == SetupRow::quit);
}

TEST_CASE("the file browser lists folders and matching files and chooses by key") {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "smt-file-browser";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "sub");
    for (const char *name : {"b.bin", "A.CUE", "notes.txt"})
        std::ofstream(root / name) << "x";
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    FileBrowser browser(ui, "Choose the disc", root, discExtensions);
    std::vector<std::string> names;
    for (const auto &entry : browser.entries)
        names.push_back(entry.filename().string());
    CHECK(names == std::vector<std::string>{"..", "sub", "A.CUE", "b.bin"});
    browser.handleEvent(makeKey(SDLK_DOWN));
    browser.handleEvent(makeKey(SDLK_RETURN));
    CHECK(browser.folder == root / "sub");
    CHECK(browser.entries.size() == 1);
    browser.handleEvent(makeKey(SDLK_BACKSPACE));
    CHECK(browser.folder == root);
    browser.handleEvent(makeKey(SDLK_DOWN));
    browser.handleEvent(makeKey(SDLK_DOWN));
    browser.handleEvent(makeKey(SDLK_DOWN));
    browser.handleEvent(makeKey(SDLK_RETURN));
    CHECK(browser.choice == root / "b.bin");
    std::filesystem::remove_all(root);
}

TEST_CASE("the file browser lists the roots above a root and enters one") {
    const std::vector<std::filesystem::path> roots = getBrowserRoots();
    REQUIRE(!roots.empty());
#ifdef _WIN32
    for (const auto &root : roots)
        CHECK(root.string().size() == 3);
#else
    CHECK(roots.front() == "/");
    for (const auto &root : roots)
        CHECK(std::filesystem::is_directory(root));
#endif
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    FileBrowser browser(ui, "Choose the disc", roots.front(), discExtensions);
    CHECK(browser.folder == roots.front());
    browser.handleEvent(makeKey(SDLK_RETURN));
    CHECK(browser.folder.empty());
    CHECK(browser.entries == roots);
    browser.handleEvent(makeKey(SDLK_RETURN));
    CHECK(browser.folder == roots.front());
    browser.handleEvent(makeKey(SDLK_BACKSPACE));
    CHECK(browser.entries == roots);
    browser.handleEvent(makeKey(SDLK_BACKSPACE));
    CHECK(browser.entries == roots);
}

TEST_CASE("the setup screen's file browser fills the row and Esc leaves it") {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "smt-setup-browser";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root);
    std::ofstream(root / "disc.bin") << "x";
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {root / "old.bin", {}}, "", root / "data");
    screen.openBrowser(SetupRow::image);
    REQUIRE(screen.browser);
    CHECK(screen.browser->folder == root);
    screen.handleEvent(makeKey(SDLK_DOWN));
    screen.handleEvent(makeKey(SDLK_RETURN));
    CHECK(!screen.browser);
    CHECK(screen.state.input.image == root / "disc.bin");
    screen.openBrowser(SetupRow::patch);
    screen.handleEvent(makeKey(SDLK_ESCAPE));
    CHECK(!screen.browser);
    CHECK(screen.state.input.patch.empty());
    std::filesystem::remove_all(root);
}

TEST_CASE("a dropped xdelta is the patch, anything else the image") {
    SetupScreenState state;
    state.message = "old";
    addSetupFile(state, "dir/patch.XDELTA");
    addSetupFile(state, "dir/disc.cue");
    CHECK(state.input.patch == "dir/patch.XDELTA");
    CHECK(state.input.image == "dir/disc.cue");
    CHECK(state.message.empty());
}

TEST_CASE("long paths show their tail") {
    CHECK(getTextTail("abcdefghij", 6) == "...hij");
    CHECK(getTextTail("abc", 6) == "abc");
}

TEST_CASE("the setup screen draws text") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {}, "Choose the disc first.", "disc");
    ui.draw();
    // The orange title and message and the grey text are on screen.
    const std::vector<u32> pixels = ui.readPixels();
    CHECK(countColor(pixels, 181, 132, 57) > 300);
    CHECK(countColor(pixels, 181, 181, 181) > 1000);
}

TEST_CASE("online rows toggle their choice") {
    OnlineScreenState state;
    CHECK(state.choices.autoUpdate);
    CHECK(state.choices.crashReports);
    state.row = OnlineRow::autoUpdate;
    CHECK_FALSE(activateOnlineRow(state));
    CHECK_FALSE(state.choices.autoUpdate);
    state.row = OnlineRow::crashReports;
    CHECK_FALSE(activateOnlineRow(state));
    CHECK_FALSE(state.choices.crashReports);
    state.row = OnlineRow::start;
    CHECK(activateOnlineRow(state));
    CHECK_FALSE(state.choices.autoUpdate);
    CHECK_FALSE(state.choices.crashReports);
}

TEST_CASE("the online choices are saved, the file's other values kept") {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "kichijoji-online-test.toml";
    std::filesystem::remove(path);
    Config before;
    REQUIRE(readSettingsFile(path.string(), before).empty());
    CHECK_FALSE(before.onlineAsked);
    {
        std::ofstream file(path);
        file << "[display]\nbrightness = 120\n";
    }
    REQUIRE(saveOnlineChoices(path.string(), {.autoUpdate = false, .crashReports = true}).empty());
    Config after;
    REQUIRE(readSettingsFile(path.string(), after).empty());
    CHECK(after.onlineAsked);
    CHECK_FALSE(after.online.autoUpdate);
    CHECK(after.online.crashReports);
    CHECK(after.display.brightness == 120);
    std::filesystem::remove(path);
    // A missing file is created with the defaults and the choices.
    REQUIRE(saveOnlineChoices(path.string(), {}).empty());
    Config created;
    REQUIRE(readSettingsFile(path.string(), created).empty());
    CHECK(created.onlineAsked);
    CHECK(created.online.autoUpdate);
    CHECK(created.online.crashReports);
    std::filesystem::remove(path);
}

TEST_CASE("a broken settings file is kept when the online choices are saved") {
    const std::filesystem::path path = std::filesystem::temp_directory_path() / "kichijoji-online-broken.toml";
    writeText(path, "[display\nbrightness = 120\n");
    CHECK_FALSE(saveOnlineChoices(path.string(), {}).empty());
    {
        std::ifstream file(path);    // closed before the remove, which Windows refuses on an open file
        CHECK(std::string(std::istreambuf_iterator<char>(file), {}) == "[display\nbrightness = 120\n");
    }
    std::filesystem::remove(path);
}

TEST_CASE("the online screen draws its rows") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    OnlineScreen screen(ui, {});
    ui.draw();
    // Grey labels, the cyan values and the selected Continue row's orange.
    const std::vector<u32> pixels = ui.readPixels();
    CHECK(countColor(pixels, 181, 181, 181) > 1000);
    CHECK(countColor(pixels, 0, 165, 206) > 20);
    CHECK(countColor(pixels, 181, 132, 57) > 200);
}

TEST_CASE("a gamepad moves through the online screen and changes its choices") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    OnlineScreen screen(ui, {});
    SDL_VirtualJoystickDesc desc;
    SDL_INIT_INTERFACE(&desc);
    desc.type = SDL_JOYSTICK_TYPE_GAMEPAD;
    desc.nbuttons = SDL_GAMEPAD_BUTTON_COUNT;
    desc.button_mask = (1u << SDL_GAMEPAD_BUTTON_COUNT) - 1;
    desc.name = "test gamepad";
    const SDL_JoystickID id = SDL_AttachVirtualJoystick(&desc);
    REQUIRE(id);
    SDL_Joystick *joystick = SDL_OpenJoystick(id);
    REQUIRE(joystick);
    auto handleEvents = [&] {
        SDL_Event event;
        while (SDL_PollEvent(&event))
            screen.handleEvent(event);
        screen.update();
        ui.draw();
    };
    auto press = [&](SDL_GamepadButton button) {
        REQUIRE(SDL_SetJoystickVirtualButton(joystick, button, true));
        handleEvents();
        REQUIRE(SDL_SetJoystickVirtualButton(joystick, button, false));
        handleEvents();
    };
    handleEvents();
    // Down from Continue wraps to the first row; A turns updates off.
    press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    CHECK(screen.state.row == OnlineRow::autoUpdate);
    press(SDL_GAMEPAD_BUTTON_SOUTH);
    CHECK_FALSE(screen.state.choices.autoUpdate);
    press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    CHECK(screen.state.row == OnlineRow::crashReports);
    press(SDL_GAMEPAD_BUTTON_SOUTH);
    CHECK_FALSE(screen.state.choices.crashReports);
    press(SDL_GAMEPAD_BUTTON_DPAD_DOWN);
    CHECK(screen.state.row == OnlineRow::start);
    CHECK_FALSE(screen.done);
    press(SDL_GAMEPAD_BUTTON_SOUTH);
    CHECK(screen.done == true);
    SDL_CloseJoystick(joystick);
    SDL_DetachVirtualJoystick(id);
}

TEST_CASE("a disc that matches no known copy can be used on a second start") {
    SetupScreenState state;
    state.input.image = "disc.cue";
    state.message = unknownDiscText;
    offerUnknownDisc(state);
    CHECK(state.unknownDisc == "disc.cue");
    CHECK(state.message.ends_with("Choose Start again to use it anyway."));
    SetupScreenState patched;
    patched.input = {"disc.cue", "patch.xdelta"};
    patched.message = unknownDiscText;
    offerUnknownDisc(patched);
    CHECK(patched.unknownDisc.empty());
}

TEST_CASE("the file browser's rows keep the list's width after going up into a longer list") {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "smt-browser-width";
    std::filesystem::remove_all(root);
    std::filesystem::create_directories(root / "start");
    for (s32 i = 0; i < 20; ++i)
        std::filesystem::create_directories(root / ("[ANDROID] Shin Megami Tensei (" + std::to_string(i) + ")"));
    std::filesystem::create_directories(root / std::string(100, 'x'));
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    FileBrowser browser(ui, "Choose the disc", root / "start", discExtensions);
    Rml::ElementDocument *document = ui.context->GetDocument(0);
    Rml::Element *rows = document->GetElementById("entries");
    const auto checkLayout = [&] {
        ui.draw();
        CHECK(document->GetElementById("title")->GetAbsoluteLeft() == 26);
        CHECK(rows->GetScrollLeft() == 0);
        for (s32 i = 0; i < rows->GetNumChildren(); ++i) {
            CHECK(rows->GetChild(i)->GetOffsetWidth() >= rows->GetOffsetWidth() - 10);
            CHECK(rows->GetChild(i)->GetOffsetHeight() == 20);
        }
    };
    checkLayout();
    browser.open(0);
    REQUIRE(browser.entries.size() == 23);
    checkLayout();
    for (s32 i = 0; i < 22; ++i)
        browser.handleEvent(makeKey(SDLK_DOWN));
    checkLayout();
    std::filesystem::remove_all(root);
}
