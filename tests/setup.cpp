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
SDL_Event makeKey(SDL_Keycode key, SDL_Keymod mod = SDL_KMOD_NONE) {
    SDL_Event event{};
    event.type = SDL_EVENT_KEY_DOWN;
    event.key.key = key;
    event.key.mod = mod;
    return event;
}

SDL_Event makeMouse(SDL_EventType type, Rml::Vector2f at) {
    SDL_Event event{};
    event.type = type;
    if (type == SDL_EVENT_MOUSE_MOTION) {
        event.motion.x = at.x;
        event.motion.y = at.y;
    } else if (type == SDL_EVENT_MOUSE_WHEEL) {
        event.wheel.mouse_x = at.x;
        event.wheel.mouse_y = at.y;
        event.wheel.y = -1;
    } else {
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = at.x;
        event.button.y = at.y;
    }
    return event;
}

Rml::Vector2f getCenter(Rml::Element *element) {
    return element->GetAbsoluteOffset(Rml::BoxArea::Border) + element->GetBox().GetSize(Rml::BoxArea::Border) / 2.0f;
}

void click(Ui &ui, auto &screen, Rml::Vector2f at) {
    screen.handleEvent(makeMouse(SDL_EVENT_MOUSE_MOTION, at));
    screen.handleEvent(makeMouse(SDL_EVENT_MOUSE_BUTTON_DOWN, at));
    screen.handleEvent(makeMouse(SDL_EVENT_MOUSE_BUTTON_UP, at));
    ui.draw();
}

std::string getFocusId(Ui &ui) {
    Rml::Element *focus = ui.context->GetFocusElement();
    return focus ? focus->GetId() : "";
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

TEST_CASE("a dialog's text spans the box, Markdown notes scroll with it and the buttons stay below") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    std::string notes = "# Kichijoji 9.9.9\n\nA beta update. See `docs/notes.md`\nfor more.\n\n## Fixes\n\n";
    for (s32 i = 0; i < 20; ++i)
        notes += "- Fix " + std::to_string(i) + ": a line that wraps\n  onto the next one in the file.\n";
    DialogScreen dialog(ui, {"Kichijoji", "Kichijoji 9.9.9 is downloaded. Restart now?", {"Restart now", "Later"}, 1, {}, notes});
    ui.draw();
    Rml::ElementDocument *document = ui.context->GetDocument(0);
    Rml::Element *text = document->GetElementById("text");
    CHECK(document->GetElementById("message")->GetOffsetHeight() == 16);
    Rml::Element *list = document->GetElementById("notes");
    REQUIRE(list->GetNumChildren() == 23);
    CHECK(list->GetChild(0)->GetInnerRML() == "Kichijoji 9.9.9");
    CHECK(list->GetChild(1)->GetInnerRML() == "A beta update. See docs/notes.md for more.");
    CHECK(list->GetChild(2)->GetInnerRML() == "Fixes");
    Rml::Element *item = list->GetChild(3);
    CHECK(item->GetClassNames() == "item");
    CHECK(item->GetInnerRML().ends_with("Fix 0: a line that wraps onto the next one in the file."));
    CHECK(item->GetOffsetHeight() == 16);
    CHECK(item->GetOffsetWidth() >= text->GetClientWidth() - 1);
    CHECK(text->GetScrollHeight() > text->GetClientHeight());
    CHECK(text->GetScrollTop() == 0);
    dialog.handleEvent(makeKey(SDLK_PAGEDOWN));
    CHECK(text->GetScrollTop() == text->GetClientHeight() - 16);
    dialog.handleEvent(makeKey(SDLK_PAGEUP));
    CHECK(text->GetScrollTop() == 0);
    CHECK(dialog.focused == 0);
    Rml::Element *box = text->GetParentNode();
    Rml::Element *last = document->GetElementById("button-1");
    CHECK(last->GetAbsoluteTop() + last->GetOffsetHeight() <= box->GetAbsoluteTop() + box->GetOffsetHeight());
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

TEST_CASE("Tab and Shift+Tab move through every setup element") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {"disc.cue", {}}, "", "disc");
    ui.draw();
    const std::vector<std::string> order{"quit", "image", "image-value", "image-browse", "patch", "patch-value",
        "patch-browse", "start"};
    for (const std::string &id : order) {
        screen.handleEvent(makeKey(SDLK_TAB));
        CHECK(getFocusId(ui) == id);
    }
    for (auto id = order.rbegin() + 1; id != order.rend(); ++id) {
        screen.handleEvent(makeKey(SDLK_TAB, SDL_KMOD_LSHIFT));
        CHECK(getFocusId(ui) == *id);
    }
    CHECK(screen.state.input.image == "disc.cue");
}

TEST_CASE("the mouse hovers and clicks setup elements, and a click elsewhere keeps the focus") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {}, "", "disc");
    ui.draw();
    Rml::ElementDocument *document = screen.document;
    screen.handleEvent(makeMouse(SDL_EVENT_MOUSE_MOTION, getCenter(document->GetElementById("quit"))));
    CHECK(document->GetElementById("quit")->IsPseudoClassSet("hover"));
    click(ui, screen, {632, 200});
    CHECK(getFocusId(ui) == "start");
    screen.handleEvent(makeKey(SDLK_DOWN));
    CHECK(getFocusId(ui) == "quit");
    click(ui, screen, getCenter(document->GetElementById("patch-label")));
    REQUIRE(screen.browser);
    screen.handleEvent(makeKey(SDLK_ESCAPE));
    CHECK(!screen.browser);
    CHECK(getFocusId(ui) == "patch");
    CHECK(!screen.ready);
}

TEST_CASE("a path typed or pasted into a setup row is its file") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {"old.cue", {}}, "", "disc");
    ui.draw();
    Rml::ElementDocument *document = screen.document;
    auto *value = static_cast<Rml::ElementFormControlInput *>(document->GetElementById("image-value"));
    click(ui, screen, getCenter(value));
    CHECK(getFocusId(ui) == "image-value");
    CHECK(screen.editingRow == SetupRow::image);
    CHECK(value->GetValue() == "old.cue");
    screen.handleEvent(makeKey(SDLK_BACKSPACE));
    CHECK(screen.state.input.image == "old.cue");
    value->SetValue("");
    SDL_Event text{};
    text.type = SDL_EVENT_TEXT_INPUT;
    text.text.text = " \"dir/new disc.cue\" ";
    screen.handleEvent(text);
    screen.handleEvent(makeKey(SDLK_RETURN));
    CHECK(screen.state.input.image == "dir/new disc.cue");
    CHECK(getFocusId(ui) == "image");
    CHECK(value->GetValue() == "dir/new disc.cue");
    click(ui, screen, getCenter(value));
    screen.handleEvent(text);
    screen.handleEvent(makeKey(SDLK_ESCAPE));
    CHECK(!screen.ready);
    CHECK(screen.state.input.image == "dir/new disc.cue");
    screen.handleEvent(makeKey(SDLK_DOWN));
    REQUIRE(SDL_SetClipboardText("'dir/patch.xdelta'"));
    screen.handleEvent(makeKey(SDLK_V, SDL_KMOD_LCTRL));
    CHECK(screen.state.input.patch == "dir/patch.xdelta");
    CHECK(getTypedPath("  C:\\Games\\SMT1.cue\r\n") == "C:\\Games\\SMT1.cue");
}

TEST_CASE("a file dropped while typing is taken and the keys still move the focus") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {}, "", "disc");
    ui.draw();
    click(ui, screen, getCenter(screen.document->GetElementById("image-value")));
    REQUIRE(screen.editingRow == SetupRow::image);
    SDL_Event drop{};
    drop.type = SDL_EVENT_DROP_FILE;
    drop.drop.data = "dir/disc.chd";
    screen.handleEvent(drop);
    drop.type = SDL_EVENT_DROP_COMPLETE;
    drop.drop.data = nullptr;
    screen.handleEvent(drop);
    screen.update();
    CHECK(screen.state.input.image == "dir/disc.chd");
    CHECK(getFocusId(ui) == "image");
    screen.handleEvent(makeKey(SDLK_DOWN));
    CHECK(getFocusId(ui) == "patch");
}

TEST_CASE("the OS file dialog's choice fills its row and gives the focus back") {
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    SetupScreen screen(ui, {}, "", "disc");
    screen.browserRow = SetupRow::patch;
    screen.fileDialog = std::make_shared<FileDialogResult>();
    screen.update();
    CHECK(screen.fileDialog);
    screen.fileDialog->file = "dir/patch.xdelta";
    screen.update();
    CHECK(!screen.fileDialog);
    CHECK(screen.state.input.patch == "dir/patch.xdelta");
    CHECK(getFocusId(ui) == "patch");
    screen.browserRow = SetupRow::image;
    screen.fileDialog = std::make_shared<FileDialogResult>();
    screen.fileDialog->file = std::filesystem::path();
    screen.fileDialog->failed = true;
    screen.update();
    CHECK(screen.browser);
    CHECK(screen.state.input.image.empty());
}

TEST_CASE("the wheel scrolls the file browser's list") {
    const std::filesystem::path root = std::filesystem::temp_directory_path() / "smt-browser-wheel";
    std::filesystem::remove_all(root);
    for (s32 i = 0; i < 40; ++i)
        std::filesystem::create_directories(root / ("folder " + std::to_string(i)));
    Gpu gpu(GpuMode::offscreen);
    Ui ui(gpu, nullptr);
    FileBrowser browser(ui, "Choose the disc", root, discExtensions);
    ui.draw();
    Rml::Element *rows = ui.context->GetDocument(0)->GetElementById("entries");
    CHECK(rows->GetScrollTop() == 0);
    browser.handleEvent(makeMouse(SDL_EVENT_MOUSE_WHEEL, getCenter(rows)));
    ui.draw();
    CHECK(rows->GetScrollTop() > 0);
    std::filesystem::remove_all(root);
}
