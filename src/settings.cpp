#include "settings.h"
#include "log.h"
#include "play.h"
#include <algorithm>
#include <charconv>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <sstream>
#include <vector>
#define TOML_EXCEPTIONS 0
#include <toml.hpp>

namespace smt {
namespace {
constexpr const char *screenModes[] = {"auto", "windowed", "borderless", "fullscreen"};
constexpr const char *aspects[] = {"original", "stretch"};
constexpr const char *confirmButtons[] = {"circle", "cross"};
constexpr const char *battleSpeeds[] = {"standard", "fast", "max", "skip"};
constexpr const char *textSpeeds[] = {"normal", "fast", "instant"};
constexpr const char *movementSpeeds[] = {"standard", "fast"};
constexpr const char *retryBattles[] = {"off", "on"};
constexpr const char *textLanguages[] = {"auto", "japanese", "english"};
constexpr const char *difficulties[] = {"easy", "normal", "expert", "custom"};
constexpr const char *rumbles[] = {"off", "on"};
constexpr const char *buttonNames[boundButtonCount] = {"up", "down", "left", "right", "cross", "circle", "triangle",
    "square", "l1", "r1", "l2", "r2", "start", "select"};
constexpr const char *buttonMenuLabels[boundButtonCount] = {"UP", "DOWN", "LEFT", "RIGHT", "CROSS", "CIRCLE",
    "TRIANGLE", "SQUARE", "L1", "R1", "L2", "R2", "START", "SELECT"};
constexpr const char *hotkeyNames[hotkeyCount] = {"save_state", "load_state"};
constexpr const char *hotkeyMenuLabels[hotkeyCount] = {"SAVE STATE", "LOAD STATE"};
constexpr const char *ditherings[] = {"original", "off"};
constexpr const char *geometryPrecisions[] = {"original", "subpixel"};
constexpr const char *textureFilterings[] = {"nearest", "bilinear"};
constexpr const char *widescreens[] = {"off", "16:9", "21:9", "auto"};
constexpr const char *overscanCrops[] = {"none", "safe_area"};
constexpr const char *screenFilters[] = {"nearest", "sharp_bilinear", "crt"};
constexpr const char *crtMasks[] = {"grille", "slot"};
constexpr const char *crtCurvatures[] = {"flat", "subtle", "normal", "strong"};
constexpr const char *offOnValues[] = {"OFF", "ON"};
constexpr const char *bugFixValues[] = {"ORIGINAL", "FIXED"};
constexpr const char *screenModeMenuValues[] = {"AUTO", "WINDOWED", "BORDERLESS", "FULLSCREEN"};
constexpr MenuText screenModeValueHelp[] = {
    {"Borderless; Alt+Enter switches to a window.", "モニター全体に表示。ＡＬＴ＋ＥＮＴＥＲでウィンドウにします"},
    {"A window of the chosen size.", "選んだ大きさのウィンドウ"},
    {"The whole monitor, mode unchanged.", "モードを変えずにモニター全体に表示"},
    {"Fullscreen at the desktop resolution.", "デスクトップの解像度で全画面に表示"}};
constexpr const char *aspectMenuValues[] = {"ORIGINAL", "STRETCH"};
constexpr MenuText aspectValueHelp[] = {
    {"4:3 with black bars.", "４：３で左右は黒"},
    {"Fills the window.", "ウィンドウ全体に広げます"}};
constexpr const char *overscanCropMenuValues[] = {"NONE", "SAFE AREA"};
constexpr MenuText overscanCropValueHelp[] = {
    {"The whole picture.", "画面全体を表示"},
    {"The middle 90%, larger.", "まん中の９０％だけを大きく表示"}};
constexpr const char *screenFilterMenuValues[] = {"NEAREST", "SHARP BILINEAR", "CRT"};
constexpr MenuText screenFilterValueHelp[] = {
    {"Sharp pixels, uneven at some sizes.", "点をそのまま大きくします。倍率によって点の大きさが揃いません"},
    {"Sharp pixels with soft edges, even sizes.", "点のさかい目だけをなめらかにし、点の大きさが揃います"},
    {"A CRT TV: scanlines and glow. More GPU work.", "ブラウン管テレビの映像。処理が重くなります"}};
constexpr const char *crtMaskMenuValues[] = {"GRILLE", "SLOT"};
constexpr MenuText crtMaskValueHelp[] = {
    {"Vertical stripes (Trinitron).", "たてに続くしま（トリニトロン）"},
    {"Short slots in a brick pattern.", "レンガのように並ぶ短いしま"}};
constexpr const char *crtCurvatureMenuValues[] = {"FLAT", "SUBTLE", "NORMAL", "STRONG"};
constexpr MenuText crtCurvatureValueHelp[] = {
    {"A flat picture.", "平らな画面"},
    {"A slightly curved tube.", "少し曲がった画面"},
    {"A curved tube, rounded corners.", "曲がった画面で、角が丸くなります"},
    {"A strongly curved tube.", "強く曲がった画面"}};
constexpr const char *ditheringMenuValues[] = {"ORIGINAL", "OFF"};
constexpr MenuText ditheringValueHelp[] = {
    {"The PS1 pattern.", "ＰＳ１のあみ目の模様"},
    {"Smooth color.", "あみ目のないなめらかな色"}};
constexpr const char *geometryPrecisionMenuValues[] = {"ORIGINAL", "SUBPIXEL"};
constexpr MenuText geometryPrecisionValueHelp[] = {
    {"Corners snap, 3D shakes.", "頂点が点に合わせて動き、３Ｄがゆれます"},
    {"Corners between pixels, steady 3D.", "頂点が点の間に置かれ、３Ｄがゆれません"}};
constexpr const char *textureFilteringMenuValues[] = {"NEAREST", "BILINEAR"};
constexpr MenuText textureFilteringValueHelp[] = {
    {"Every texel a sharp square.", "模様の点がそのまま見えます"},
    {"Smooth 3D textures. Text and 2D stay.", "３Ｄの模様をなめらかにします。文字と２Ｄはそのまま"}};
constexpr const char *widescreenMenuValues[] = {"OFF", "16:9", "21:9", "AUTO"};
constexpr MenuText widescreenValueHelp[] = {
    {"4:3, as the PS1.", "ＰＳ１の４：３"},
    {"For 16:9 displays.", "１６：９の画面に"},
    {"For 21:9 displays.", "２１：９の画面に"},
    {"Match the display.", "モニターの形に合わせます"}};
/// By internal scale from 0: the picture drawn and the display height it suits.
constexpr MenuText internalScaleValueHelp[] = {{"Fills the window, up to 8x.", "画面を覆う最大の倍率（８倍まで）"},
    {"320x240, the PS1's.", "３２０×２４０、ＰＳ１のまま"},
    {"640x480, for 480p displays.", "６４０×４８０、４８０Ｐの画面に"},
    {"960x720, for 720p displays.", "９６０×７２０、７２０Ｐの画面に"},
    {"1280x960, for 1080p displays.", "１２８０×９６０、１０８０Ｐの画面に"},
    {"1600x1200, for 1200p displays.", "１６００×１２００、１２００Ｐの画面に"},
    {"1920x1440, for 1440p displays.", "１９２０×１４４０、１４４０Ｐの画面に"},
    {"2240x1680, for 1680p displays.", "２２４０×１６８０、１６８０Ｐの画面に"},
    {"2560x1920, for 4K displays.", "２５６０×１９２０、４Ｋの画面に"}};
constexpr const char *confirmMenuValues[] = {"CIRCLE", "CROSS"};
constexpr MenuText confirmValueHelp[] = {
    {"Circle confirms, Cross cancels.", "○で決定、×で取り消し"},
    {"Cross confirms, Circle cancels.", "×で決定、○で取り消し"}};
constexpr MenuText rumbleValueHelp[] = {
    {"No rumble.", "振動しません"},
    {"Harder for bigger events.", "大きなできごとほど強く振動"}};
constexpr const char *battleSpeedMenuValues[] = {"STANDARD", "FAST", "MAX", "SKIP"};
constexpr MenuText battleSpeedValueHelp[] = {
    {"As the battle options set it.", "ゲームのオプションのとおり"},
    {"Text at once, animations x2.", "メッセージを一度に表示し、アニメーションは２倍の速さ"},
    {"Animations x4, text goes on.", "アニメーションは４倍の速さ、メッセージは少し待って進みます"},
    {"No attack animations, no waits.", "攻撃のアニメーションなし、メッセージは待たずに進みます"}};
constexpr const char *textSpeedMenuValues[] = {"NORMAL", "FAST", "INSTANT"};
constexpr MenuText textSpeedValueHelp[] = {
    {"One character a frame.", "１文字ずつ表示"},
    {"Up to each prompt at once.", "次のボタン待ちまで一度に表示"},
    {"Fast, and lines scroll at once.", "速いに加えて、行の送りもすぐに終わります"}};
constexpr const char *movementSpeedMenuValues[] = {"STANDARD", "FAST"};
constexpr MenuText movementSpeedValueHelp[] = {
    {"A step takes 10 frames, a turn 12.", "１歩は１０フレーム、回転は１２フレーム"},
    {"Twice as fast.", "２倍の速さ"}};
constexpr MenuText retryBattleValueHelp[] = {
    {"A lost battle is game over.", "負けるとゲームオーバー"},
    {"Retry the battle or give up.", "リトライで同じ戦闘を始めから、ギブアップでゲームオーバー"}};
constexpr const char *textLanguageMenuValues[] = {"AUTO", "JAPANESE", "ENGLISH"};
constexpr MenuText textLanguageValueHelp[] = {
    {"The disc's language.", "ディスクのことば"},
    {"Needs the Japanese disc.", "日本のディスクのとき"},
    {"Needs the English patch disc.", "英文のパッチのディスクのとき"}};
constexpr const char *difficultyMenuValues[] = {"EASY", "NORMAL", "EXPERT", "CUSTOM"};
constexpr MenuText difficultyValueHelp[] = {
    {"Damage taken x0.75, dealt x1.25. Encounters x0.75, EXP/macca x1.5.",
        "受けるダメージと遭遇×０．７５、与えるダメージ×１．２５、経験値とマッカ×１．５"},
    {"The game's normal mode.", "ゲームのノーマルモード"},
    {"The game's expert mode.", "ゲームのエキスパートモード"},
    {"The five scales below.", "下の５つの倍率を使います"}};
constexpr const char *groupOrder[] = {"display", "render", "audio", "input", "play", "language", "online", "debug"};
constexpr u32 maxScale = 8;
constexpr u32 maxPercent = 100;
constexpr u32 minBrightness = 50, maxBrightness = 200;
constexpr u32 minDeadZone = 10, maxDeadZone = 90;
constexpr u32 minGainScale = 50, maxGainScale = 200;
constexpr u32 originalPercent = 100;
constexpr u32 minWideFov = 70;
// originalChoices bits.
constexpr u32 firstValue = 1u << 0, secondValue = 1u << 1, thirdValue = 1u << 2;

bool usesCrt(const Config &c) { return c.display.screenFilter == ScreenFilter::crt; }
bool usesWidescreen(const Config &c) { return c.render.widescreen != Widescreen::off; }
bool usesStick(const Config &c) { return c.input.stickAsDpad; }
bool usesRumble(const Config &c) { return c.input.rumble == Rumble::on; }
bool usesCustomDifficulty(const Config &c) { return c.play.difficulty == Difficulty::custom; }
void startCustomDifficulty(Config &c) {
    const DifficultyScales scales = getDifficultyScales(c.play);
    c.play.expert = c.play.difficulty == Difficulty::expert;
    c.play.damageTaken = scales.damageTaken;
    c.play.damageDealt = scales.damageDealt;
    c.play.expGain = scales.expGain;
    c.play.moneyGain = scales.moneyGain;
    c.play.encounterRate = scales.encounterRate;
    c.play.difficulty = Difficulty::custom;
}
u32 getPresetExpert(const Config &c) { return c.play.difficulty == Difficulty::expert; }
u32 getPresetDamageTaken(const Config &c) { return getDifficultyScales(c.play).damageTaken; }
u32 getPresetDamageDealt(const Config &c) { return getDifficultyScales(c.play).damageDealt; }
u32 getPresetExpGain(const Config &c) { return getDifficultyScales(c.play).expGain; }
u32 getPresetMoneyGain(const Config &c) { return getDifficultyScales(c.play).moneyGain; }
u32 getPresetEncounterRate(const Config &c) { return getDifficultyScales(c.play).encounterRate; }

template <typename T>
T &getField(Config &config, const Setting &setting) {
    return *static_cast<T *>(setting.field(config, setting.index));
}

template <typename T>
const T &getField(const Config &config, const Setting &setting) {
    return *static_cast<const T *>(setting.field(const_cast<Config &>(config), setting.index));
}

std::vector<Setting> makeSettings() {
    static std::vector<std::string> bindingKeys, bindingLabels;
    for (const char *button : buttonNames) {
        bindingKeys.push_back(std::string("input.key_") + button);
        bindingLabels.push_back(std::string("Key for ") + button);
    }
    for (const char *button : buttonNames) {
        bindingKeys.push_back(std::string("input.pad_") + button);
        bindingLabels.push_back(std::string("Gamepad for ") + button);
    }
    for (const char *hotkey : hotkeyNames) {
        bindingKeys.push_back(std::string("input.key_") + hotkey);
        bindingLabels.push_back(std::string("Key for ") + hotkey);
    }
    for (const char *hotkey : hotkeyNames) {
        bindingKeys.push_back(std::string("input.pad_") + hotkey);
        bindingLabels.push_back(std::string("Gamepad for ") + hotkey);
    }
    std::vector<Setting> rows = {
        {.key = "display.screen_mode", .type = SettingType::choice, .label = "Screen mode",
            .description = "Window or fullscreen.", .choices = screenModes,
            .preview = SettingPreview::live, .page = SettingPage::display, .menuLabel = "SCREEN MODE",
            .menuValues = screenModeMenuValues,
            .help = {"Window or fullscreen.", "ウィンドウか全画面かを選びます"},
            .valueHelp = screenModeValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.display.screenMode; }},
        {.key = "display.scale", .type = SettingType::number, .label = "Window size",
            .description = "Window size as a multiple of 320x240; auto: the largest that fits the display.",
            .minimum = 1, .maximum = maxScale, .zeroName = "auto", .preview = SettingPreview::live, .page = SettingPage::display, .step = 1,
            .format = NumberFormat::times, .menuLabel = "WINDOW SIZE",
            .help = {"Window size as a multiple of 320x240. AUTO: the largest that fits.",
                "ウィンドウの大きさ。３２０×２４０の何倍か。ＡＵＴＯは画面に収まる最大"},
            .field = [](Config &c, u32) -> void * { return &c.display.scale; }},
        {.key = "display.vsync", .type = SettingType::flag, .label = "V-Sync",
            .description = "Shows frames in step with the monitor: no tearing, up to one refresh of delay.",
            .preview = SettingPreview::live, .page = SettingPage::display, .menuLabel = "V-SYNC",
            .menuValues = offOnValues,
            .help = {"Shows frames in step with the monitor: no tearing, up to one refresh of delay.",
                "モニターの更新に合わせて表示します。画面の乱れはなくなり、最大１回分の遅れが出ます"},
            .field = [](Config &c, u32) -> void * { return &c.display.vsync; }},
        {.key = "display.fps_cap", .type = SettingType::number, .label = "FPS cap",
            .description = "Images shown per second at most, with frame interpolation; display: up to the display's "
                           "refresh rate. 30 is the game's own rate.",
            .minimum = minFpsCap, .maximum = maxFpsCap, .zeroName = "display", .stops = fpsCapStops,
            .preview = SettingPreview::live, .page = SettingPage::display, .step = 10, .menuLabel = "FPS CAP",
            .help = {"Images shown per second at most. DISPLAY: up to the refresh rate.",
                "１びょうに表示する画面の数の上限です。ＤＩＳＰＬＡＹはモニターの更新回数まで"},
            .field = [](Config &c, u32) -> void * { return &c.display.fpsCap; }},
        {.key = "display.aspect", .type = SettingType::choice, .label = "Aspect",
            .description = "Shape of the picture.", .choices = aspects, .originalChoices = firstValue,
            .preview = SettingPreview::live, .page = SettingPage::display, .menuLabel = "ASPECT",
            .menuValues = aspectMenuValues,
            .help = {"Shape of the picture.", "画面の形です"},
            .valueHelp = aspectValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.display.aspect; }},
        {.key = "display.integer_scale", .type = SettingType::flag, .label = "Integer scaling",
            .description = "Scales by whole multiples only, so every pixel has the same size. Leaves a border.",
            .preview = SettingPreview::live, .page = SettingPage::display, .menuLabel = "INTEGER SCALING",
            .menuValues = offOnValues,
            .help = {"Scales by whole multiples only, so every pixel has the same size.",
                "整数倍だけで大きくし、すべての点を同じ大きさにします"},
            .field = [](Config &c, u32) -> void * { return &c.display.integerScale; }},
        {.key = "display.brightness", .type = SettingType::number, .label = "Brightness",
            .description = "Percent. Above 100 lightens dark shades, below 100 darkens them. Black and white stay.",
            .minimum = minBrightness, .maximum = maxBrightness, .originalNumber = originalPercent,
            .preview = SettingPreview::live, .page = SettingPage::display, .step = 5, .format = NumberFormat::percent,
            .menuLabel = "BRIGHTNESS",
            .help = {"Above 100 lightens dark shades, below 100 darkens them.",
                "１００より上で暗い色が明るくなり、下で暗くなります"},
            .field = [](Config &c, u32) -> void * { return &c.display.brightness; }},
        {.key = "display.overscan_crop", .type = SettingType::choice, .label = "Overscan crop",
            .description = "Hides the edge of the picture a TV hid.", .choices = overscanCrops,
            .originalChoices = firstValue, .preview = SettingPreview::live,
            .page = SettingPage::display, .menuLabel = "OVERSCAN CROP", .menuValues = overscanCropMenuValues,
            .help = {"Hides the edge a TV hid.", "テレビで見えなかった画面の端を隠します"},
            .valueHelp = overscanCropValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.display.overscanCrop; }},
        {.key = "display.screen_filter", .type = SettingType::choice, .label = "Screen filter",
            .description = "How the picture is scaled to the window. crt is Real CRT Phosphor by gunkun.",
            .choices = screenFilters, .originalChoices = firstValue, .preview = SettingPreview::live,
            .page = SettingPage::display, .menuLabel = "SCREEN FILTER", .menuValues = screenFilterMenuValues,
            .help = {"How the picture is scaled.", "画面を大きくする方法です"},
            .valueHelp = screenFilterValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.display.screenFilter; }},
        {.key = "display.crt_mask", .type = SettingType::choice, .label = "CRT mask",
            .description = "The CRT filter's phosphor mask.",
            .choices = crtMasks, .preview = SettingPreview::live,
            .page = SettingPage::display, .menuLabel = "CRT MASK", .menuValues = crtMaskMenuValues,
            .help = {"The CRT filter's phosphor mask.", "ブラウン管の点の形です"},
            .valueHelp = crtMaskValueHelp,
            .isUsed = usesCrt,
            .field = [](Config &c, u32) -> void * { return &c.display.crtMask; }},
        {.key = "display.crt_curvature", .type = SettingType::choice, .label = "CRT curvature",
            .description = "How much the CRT filter bends the picture.",
            .choices = crtCurvatures, .preview = SettingPreview::live,
            .page = SettingPage::display, .menuLabel = "CRT CURVATURE", .menuValues = crtCurvatureMenuValues,
            .help = {"How much the CRT filter bends the picture.", "ブラウン管のガラスの曲がりです"},
            .valueHelp = crtCurvatureValueHelp,
            .isUsed = usesCrt,
            .field = [](Config &c, u32) -> void * { return &c.display.crtCurvature; }},
        {.key = "display.crt_intensity", .type = SettingType::number, .label = "CRT intensity",
            .description = "Percent. How strong the CRT filter's scanlines, mask and glow are; 0 is the plain picture.",
            .minimum = 0, .maximum = maxPercent, .preview = SettingPreview::live, .page = SettingPage::display,
            .step = 10, .format = NumberFormat::percent, .menuLabel = "CRT INTENSITY",
            .help = {"How strong the CRT scanlines, mask and glow are.", "ブラウン管の横のしまと光の強さです"},
            .isUsed = usesCrt,
            .field = [](Config &c, u32) -> void * { return &c.display.crtIntensity; }},
        {.key = "render.internal_scale", .type = SettingType::number, .label = "Internal resolution",
            .description = "Draws at this multiple of 320x240: smoother edges and 3D, more GPU work. auto fits the "
                           "window, up to 8.",
            .minimum = 1, .maximum = maxInternalScale, .zeroName = "auto", .originalNumber = 1,
            .preview = SettingPreview::compare,
            .page = SettingPage::render, .step = 1, .format = NumberFormat::resolution, .menuLabel = "RESOLUTION",
            .help = {"Draws at a higher resolution: smoother 3D, more GPU work.",
                "高い解像度で描きます。３Ｄがなめらかになり、処理が重くなります"},
            .valueHelp = internalScaleValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.render.internalScale; }},
        {.key = "render.dithering", .type = SettingType::choice, .label = "Dithering",
            .description = "The checkered pattern the PS1 draws over shaded surfaces to hide color steps.",
            .choices = ditherings, .originalChoices = firstValue, .preview = SettingPreview::compare,
            .page = SettingPage::render, .menuLabel = "DITHERING", .menuValues = ditheringMenuValues,
            .help = {"The PS1 pattern that hides color steps.", "ＰＳ１が色の段差を隠すために重ねるあみ目の模様です"},
            .valueHelp = ditheringValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.render.dithering; }},
        {.key = "render.geometry_precision", .type = SettingType::choice, .label = "Geometry precision",
            .description = "Where the corners of 3D surfaces land on screen. 2D and menus stay.",
            .choices = geometryPrecisions, .originalChoices = firstValue, .preview = SettingPreview::compare,
            .page = SettingPage::render, .menuLabel = "VERTEX PRECISION", .menuValues = geometryPrecisionMenuValues,
            .help = {"Where 3D corners land on screen.", "３Ｄの頂点が画面のどこに置かれるかです。２Ｄと文字は変わりません"},
            .valueHelp = geometryPrecisionValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.render.geometryPrecision; }},
        {.key = "render.texture_filtering", .type = SettingType::choice, .label = "Texture filtering",
            .description = "How 3D textures look up close. Menus, text and 2D stay sharp.",
            .choices = textureFilterings, .originalChoices = firstValue, .preview = SettingPreview::compare,
            .page = SettingPage::render, .menuLabel = "TEXTURE FILTER", .menuValues = textureFilteringMenuValues,
            .help = {"How 3D textures look up close.", "壁やゆかの模様の見え方です"},
            .valueHelp = textureFilteringValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.render.textureFiltering; }},
        {.key = "render.frame_interpolation", .type = SettingType::flag, .label = "Frame interpolation",
            .description = "Draws images between the game's frames, up to the display's refresh rate, for smoother "
                           "motion. Adds a few milliseconds of delay.",
            .originalChoices = firstValue, .preview = SettingPreview::live, .page = SettingPage::render,
            .menuLabel = "INTERPOLATION", .menuValues = offOnValues,
            .help = {"Smoother motion: images between frames, shown a few ms later.",
                "コマの間の画面を描き、動きをなめらかにします。わずかにおくれます"},
            .field = [](Config &c, u32) -> void * { return &c.render.frameInterpolation; }},
        {.key = "render.widescreen", .type = SettingType::choice, .label = "Widescreen",
            .description = "Draws 3D and the map wider. Text, menus and enemies stay in the middle.",
            .choices = widescreens, .originalChoices = firstValue, .preview = SettingPreview::live,
            .page = SettingPage::render, .menuLabel = "WIDESCREEN", .menuValues = widescreenMenuValues,
            .help = {"3D and the map drawn wider, menus in the middle.",
                "３Ｄとマップをワイド画面に描きます。文字とメニューはまん中のまま"},
            .valueHelp = widescreenValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.render.widescreen; }},
        {.key = "render.wide_fov", .type = SettingType::number, .label = "Widescreen field of view",
            .description = "Percent of the 3D field of view with widescreen on. Less zooms in, so the scene fills more "
                           "of the wide picture.",
            .minimum = minWideFov, .maximum = originalPercent, .originalNumber = originalPercent,
            .preview = SettingPreview::live, .page = SettingPage::render, .step = 5,
            .format = NumberFormat::percent, .menuLabel = "WIDE FOV",
            .help = {"3D field of view with widescreen. Less zooms in.", "ワイド画面の３Ｄの視野です。小さいほど近づきます"},
            .isUsed = usesWidescreen,
            .field = [](Config &c, u32) -> void * { return &c.render.wideFov; }},
        {.key = "audio.master_volume", .type = SettingType::number, .label = "Volume",
            .description = "Percent. Volume of all sound.", .minimum = 0, .maximum = maxPercent,
            .page = SettingPage::audio, .step = 5, .format = NumberFormat::percent, .menuLabel = "VOLUME",
            .help = {"Volume of all sound.", "すべての音の音量（％）"},
            .field = [](Config &c, u32) -> void * { return &c.audio.masterVolume; }},
        {.key = "audio.movie_volume", .type = SettingType::number, .label = "Movie volume",
            .description = "Percent. Volume of the movies.", .minimum = 0, .maximum = maxPercent,
            .page = SettingPage::audio, .step = 5, .format = NumberFormat::percent, .menuLabel = "MOVIE VOLUME",
            .help = {"Volume of the movies.", "ムービーの音量（％）"},
            .field = [](Config &c, u32) -> void * { return &c.audio.movieVolume; }},
        {.key = "audio.mute_unfocused", .type = SettingType::flag, .label = "Mute in background",
            .description = "No sound while another window has the focus.",
            .page = SettingPage::audio, .menuLabel = "BACKGROUND MUTE", .menuValues = offOnValues,
            .help = {"No sound while another window has the focus.", "ほかのウィンドウを使っている間は音を出しません"},
            .field = [](Config &c, u32) -> void * { return &c.audio.muteUnfocused; }},
        {.key = "audio.output_device", .type = SettingType::text, .label = "Output device",
            .description = "The playback device by its system name. Empty, or a device not connected, plays on the "
                           "system's default.",
            .page = SettingPage::audio, .menuLabel = "OUTPUT DEVICE",
            .help = {"The device that plays the sound. DEFAULT follows the system.", "音を出す機器です。ＤＥＦＡＵＬＴはシステムの設定のとおり"},
            .field = [](Config &c, u32) -> void * { return &c.audio.outputDevice; }},
    };
    for (u32 i = 0; i < boundButtonCount; i++)
        rows.push_back({.key = bindingKeys[i].c_str(), .type = SettingType::text, .label = bindingLabels[i].c_str(),
            .description = "Keyboard keys of the pad buttons, by SDL key name (\"Up\", \"X\", \"Return\"). Empty: no key.",
            .index = i, .page = SettingPage::keyboard, .menuLabel = buttonMenuLabels[i],
            .help = {"The key for this button. Circle, then press a key.", "このボタンのキーです。○を押してからキーを押します"},
            .field = [](Config &c, u32 index) -> void * { return &c.input.keys[index]; }});
    for (u32 i = 0; i < hotkeyCount; i++)
        rows.push_back({.key = bindingKeys[2 * boundButtonCount + i].c_str(), .type = SettingType::text,
            .label = bindingLabels[2 * boundButtonCount + i].c_str(),
            .description = "Keys of the save state hotkeys, by SDL key name. Empty: no key.",
            .index = i, .page = SettingPage::keyboard, .menuLabel = hotkeyMenuLabels[i],
            .help = {"The key for this hotkey. Circle, then press a key.", "このホットキーのキーです。○を押してからキーを押します"},
            .field = [](Config &c, u32 index) -> void * { return &c.input.hotkeyKeys[index]; }});
    for (u32 i = 0; i < boundButtonCount; i++)
        rows.push_back({.key = bindingKeys[boundButtonCount + i].c_str(), .type = SettingType::text,
            .label = bindingLabels[boundButtonCount + i].c_str(),
            .description = "Gamepad buttons or axes of the pad buttons, by SDL name (\"a\" is the bottom face button, "
                           "\"dpup\", \"leftshoulder\", \"lefttrigger\").",
            .index = i, .page = SettingPage::gamepad, .menuLabel = buttonMenuLabels[i],
            .help = {"The gamepad button for this button. Circle, then press one.", "このボタンのパッドのボタンです。○を押してからボタンを押します"},
            .field = [](Config &c, u32 index) -> void * { return &c.input.gamepadButtons[index]; }});
    for (u32 i = 0; i < hotkeyCount; i++)
        rows.push_back({.key = bindingKeys[2 * boundButtonCount + hotkeyCount + i].c_str(), .type = SettingType::text,
            .label = bindingLabels[2 * boundButtonCount + hotkeyCount + i].c_str(),
            .description = "Gamepad buttons of the save state hotkeys, by SDL name; \"back+lefttrigger\" fires when "
                           "the left trigger is pressed while Select is held. That press does not reach the game.",
            .index = i, .page = SettingPage::gamepad, .menuLabel = hotkeyMenuLabels[i],
            .help = {"The gamepad buttons for this hotkey: hold the first, press the second.",
                "このホットキーのパッドのボタンです。始めのボタンを押したまま次を押します"},
            .field = [](Config &c, u32 index) -> void * { return &c.input.hotkeyGamepad[index]; }});
    rows.insert(rows.end(), {
        {.key = "input.confirm", .type = SettingType::choice, .label = "Confirm button",
            .description = "The button that confirms in menus.", .choices = confirmButtons,
            .originalChoices = firstValue, .page = SettingPage::controls, .menuLabel = "CONFIRM BUTTON",
            .menuValues = confirmMenuValues,
            .help = {"The button that confirms.", "メニューで決定するボタンです"},
            .valueHelp = confirmValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.input.confirm; }},
        {.key = "input.stick_as_dpad", .type = SettingType::flag, .label = "Stick as D-pad",
            .description = "The left stick presses the direction buttons.",
            .page = SettingPage::controls, .menuLabel = "STICK AS D-PAD", .menuValues = offOnValues,
            .help = {"The left stick presses the directions.", "左スティックで方向ボタンを押します"},
            .field = [](Config &c, u32) -> void * { return &c.input.stickAsDpad; }},
        {.key = "input.dead_zone", .type = SettingType::number, .label = "Stick dead zone",
            .description = "Percent. How far the stick moves before it presses a direction.", .minimum = minDeadZone,
            .maximum = maxDeadZone, .page = SettingPage::controls, .step = 5, .format = NumberFormat::percent,
            .menuLabel = "STICK DEAD ZONE",
            .help = {"How far the stick moves before it presses a direction.", "方向が入るまでのスティックの遊び（％）"},
            .isUsed = usesStick,
            .field = [](Config &c, u32) -> void * { return &c.input.deadZone; }},
        {.key = "input.rumble", .type = SettingType::choice, .label = "Rumble",
            .description = "Gamepad rumble at screen shakes, hits on the party, damage to the hero, Critical and "
                           "demon deaths.",
            .choices = rumbles, .originalChoices = firstValue, .preview = SettingPreview::clip,
            .page = SettingPage::controls, .menuLabel = "RUMBLE", .menuValues = offOnValues,
            .help = {"Rumble at shakes, hits, damage, Critical and demon deaths.",
                "画面のゆれ、味方への攻撃、主人公のダメージ、クリティカル、悪魔の死でパッドが振動します"},
            .valueHelp = rumbleValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.input.rumble; }},
        {.key = "input.rumble_strength", .type = SettingType::number, .label = "Rumble strength",
            .description = "Percent. How hard the gamepad rumbles.",
            .minimum = 0, .maximum = maxPercent, .preview = SettingPreview::clip, .page = SettingPage::controls,
            .step = 5, .format = NumberFormat::percent, .menuLabel = "RUMBLE STRENGTH",
            .help = {"How hard the gamepad rumbles.", "振動の強さ（％）"},
            .isUsed = usesRumble,
            .field = [](Config &c, u32) -> void * { return &c.input.rumbleStrength; }},
        {.key = "play.battle_speed", .type = SettingType::choice, .label = "Battle speed",
            .description = "Speed of battle text and animations, also in auto battle.",
            .choices = battleSpeeds, .originalChoices = firstValue, .preview = SettingPreview::clip,
            .page = SettingPage::gameplay, .menuLabel = "BATTLE SPEED", .menuValues = battleSpeedMenuValues,
            .help = {"Battle text and animation speed.", "戦闘のメッセージとアニメーションの速さです"},
            .valueHelp = battleSpeedValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.play.battleSpeed; }},
        {.key = "play.text_speed", .type = SettingType::choice, .label = "Text speed",
            .description = "Message speed outside battle; sets the game's MESSAGE SPEED. Hold Circle to skip to the "
                           "next choice.",
            .choices = textSpeeds, .originalChoices = firstValue, .preview = SettingPreview::clip,
            .page = SettingPage::gameplay, .menuLabel = "TEXT SPEED", .menuValues = textSpeedMenuValues,
            .help = {"Message speed outside battle. Hold Circle to skip to a choice.",
                "戦闘以外のメッセージの速さです。○を押し続けると次の選択まで飛ばします"},
            .valueHelp = textSpeedValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.play.textSpeed; }},
        {.key = "play.movement_speed", .type = SettingType::choice, .label = "Movement speed",
            .description = "Walking and turning speed in dungeons and on the map. Steps and encounters stay.",
            .choices = movementSpeeds, .originalChoices = firstValue, .preview = SettingPreview::clip,
            .page = SettingPage::gameplay, .menuLabel = "MOVEMENT SPEED", .menuValues = movementSpeedMenuValues,
            .help = {"Walking and turning speed.", "ダンジョンの移動と回転、２Ｄマップの移動の速さです"},
            .valueHelp = movementSpeedValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.play.movementSpeed; }},
        {.key = "play.retry_battle", .type = SettingType::choice, .label = "Retry battle",
            .description = "A lost battle offers Retry, the same battle from its start, or Give up. Applies from the "
                           "next battle.",
            .choices = retryBattles, .originalChoices = firstValue,
            .page = SettingPage::gameplay, .menuLabel = "RETRY BATTLE", .menuValues = offOnValues,
            .help = {"Lost battles offer a retry.", "負けた戦闘をやり直せます"},
            .valueHelp = retryBattleValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.play.retryBattle; }},
        {.key = "play.save_states", .type = SettingType::flag, .label = "Save states",
            .description = "Save anywhere with a hotkey, load with another (input.key_save_state and the rest), also "
                           "on the title screen. One slot, saves/savestate.state. A state from another version is refused.",
            .originalChoices = firstValue, .page = SettingPage::gameplay, .menuLabel = "SAVE STATES",
            .menuValues = offOnValues,
            .help = {"F5 or Select+L2 saves anywhere, F8 or Select+R2 loads.",
                "Ｆ５かＳＥＬＥＣＴ＋Ｌ２でセーブ、Ｆ８かＳＥＬＥＣＴ＋Ｒ２でロードします"},
            .field = [](Config &c, u32) -> void * { return &c.play.saveStates; }},
        {.key = "play.autosave", .type = SettingType::flag, .label = "Autosave",
            .description = "Saves the game to saves/autosave.auto on each room or map change, when the field is idle "
                           "(never in battle, events or menus). Load it from the AUTO row of the title's LOAD GAME list.",
            .originalChoices = firstValue, .page = SettingPage::gameplay, .menuLabel = "AUTOSAVE",
            .menuValues = offOnValues,
            .help = {"Saves on each room change. Load it from LOAD's AUTO row.",
                "部屋やマップが変わるたびにセーブします。ロードのＡＵＴＯから続けられます"},
            .field = [](Config &c, u32) -> void * { return &c.play.autosave; }},
        {.key = "play.default_names", .type = SettingType::flag, .label = "Default names",
            .description = "The four name entries (hero, heroine, Law Hero, Chaos Hero) start with the names of the "
                           "Steven Report guide (Kazuya, Yuka, Yuji, Takeshi) and can still be edited. Applies from the "
                           "next name entry.",
            .originalChoices = firstValue, .page = SettingPage::gameplay, .menuLabel = "DEFAULT NAMES",
            .menuValues = offOnValues,
            .help = {"Name entries start filled in.", "名前の入力に最初から名前が入っています"},
            .field = [](Config &c, u32) -> void * { return &c.play.defaultNames; }},
        {.key = "play.fix_breaking_bugs", .type = SettingType::flag, .label = "Fix breaking bugs",
            .description = "Fixes the original game's bugs that crash, lock up or lose progress (docs/bugs.md).",
            .originalChoices = firstValue, .page = SettingPage::gameplay, .menuLabel = "BREAKING BUGS",
            .menuValues = bugFixValues,
            .help = {"Bugs that crash or lock up the game.", "ゲームが止まるバグです"},
            .field = [](Config &c, u32) -> void * { return &c.play.fixBreakingBugs; }},
        {.key = "play.fix_behaviour_bugs", .type = SettingType::flag, .label = "Fix behaviour bugs",
            .description = "Fixes the original game's other bugs, which change what the game does (docs/bugs.md).",
            .originalChoices = firstValue, .page = SettingPage::gameplay, .menuLabel = "OTHER BUGS",
            .menuValues = bugFixValues,
            .help = {"Bugs that change what the game does.", "ゲームの動きが変わるバグです"},
            .field = [](Config &c, u32) -> void * { return &c.play.fixBehaviourBugs; }},
        {.key = "language.text", .type = SettingType::choice, .label = "Text language",
            .description = "The language of the game's text and these options. It follows the disc: English needs "
                           "the English patch disc. Applies at the next start.",
            .choices = textLanguages,
            .page = SettingPage::gameplay, .menuLabel = "TEXT LANGUAGE", .menuValues = textLanguageMenuValues,
            .help = {"Follows the disc. Applies at the next start.",
                "ゲームのことば。ディスクのものになります。次のスタートから"},
            .valueHelp = textLanguageValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.language.text; }},
        {.key = "language.subtitles", .type = SettingType::flag, .label = "Movie subtitles",
            .description = "English subtitles in the opening, title and game over movies, from the English patch. "
                           "English disc only.",
            .originalChoices = secondValue, .page = SettingPage::gameplay, .menuLabel = "SUBTITLES",
            .menuValues = offOnValues,
            .help = {"English movie subtitles. English disc only.", "ムービーに英文の字幕を出します。英文のディスクのときだけ"},
            .field = [](Config &c, u32) -> void * { return &c.language.subtitles; }},
        {.key = "play.difficulty", .type = SettingType::choice, .label = "Difficulty",
            .description = "How hard the game is. Applies at once and overrides a loaded save's mode. Expert mode "
                           "rolls encounters by the area's level, lets ESCAPE fail and lets enemies call for help.",
            .choices = difficulties, .originalChoices = secondValue | thirdValue,
            .page = SettingPage::difficulty, .menuLabel = "DIFFICULTY", .menuValues = difficultyMenuValues,
            .help = {"Overrides a loaded save's mode.", "ゲームの難しさです。ロードしたセーブのモードより優先されます"},
            .valueHelp = difficultyValueHelp,
            .field = [](Config &c, u32) -> void * { return &c.play.difficulty; }},
        {.key = "play.expert", .type = SettingType::flag, .label = "Expert mode",
            .description = "The game's expert mode, with difficulty custom.",
            .page = SettingPage::difficulty, .menuLabel = "EXPERT MODE", .menuValues = offOnValues,
            .help = {"The game's expert mode. Only with difficulty custom.", "ゲームのエキスパートモード。難しさがカスタムのときだけ使います"},
            .isUsed = usesCustomDifficulty, .getUnusedValue = getPresetExpert, .makeUsed = startCustomDifficulty,
            .field = [](Config &c, u32) -> void * { return &c.play.expert; }},
        {.key = "play.damage_taken", .type = SettingType::number, .label = "Damage taken",
            .description = "Percent. Damage to the party in battle, from traps and damage floors, with difficulty "
                           "custom. Traps and floors never kill a member they would not kill.",
            .minimum = minGainScale, .maximum = maxGainScale, .originalNumber = originalPercent,
            .page = SettingPage::difficulty, .step = 10, .format = NumberFormat::percent, .menuLabel = "DAMAGE TAKEN",
            .help = {"Damage to the party. Only with difficulty custom.", "味方が受けるダメージ（％）。難しさがカスタムのときだけ使います"},
            .isUsed = usesCustomDifficulty, .getUnusedValue = getPresetDamageTaken, .makeUsed = startCustomDifficulty,
            .field = [](Config &c, u32) -> void * { return &c.play.damageTaken; }},
        {.key = "play.damage_dealt", .type = SettingType::number, .label = "Damage dealt",
            .description = "Percent. Damage the party deals to enemies in battle (attacks, magic and items), with "
                           "difficulty custom.",
            .minimum = minGainScale, .maximum = maxGainScale, .originalNumber = originalPercent,
            .page = SettingPage::difficulty, .step = 10, .format = NumberFormat::percent, .menuLabel = "DAMAGE DEALT",
            .help = {"Damage to the enemies. Only with difficulty custom.", "敵に与えるダメージ（％）。難しさがカスタムのときだけ使います"},
            .isUsed = usesCustomDifficulty, .getUnusedValue = getPresetDamageDealt, .makeUsed = startCustomDifficulty,
            .field = [](Config &c, u32) -> void * { return &c.play.damageDealt; }},
        {.key = "play.exp_gain", .type = SettingType::number, .label = "EXP gain",
            .description = "Percent. EXP after a won battle, with difficulty custom.",
            .minimum = minGainScale, .maximum = maxGainScale, .originalNumber = originalPercent,
            .page = SettingPage::difficulty, .step = 10, .format = NumberFormat::percent, .menuLabel = "EXP GAIN",
            .help = {"Battle EXP. Only with difficulty custom.", "戦闘で得る経験値（％）。難しさがカスタムのときだけ使います"},
            .isUsed = usesCustomDifficulty, .getUnusedValue = getPresetExpGain, .makeUsed = startCustomDifficulty,
            .field = [](Config &c, u32) -> void * { return &c.play.expGain; }},
        {.key = "play.money_gain", .type = SettingType::number, .label = "Macca gain",
            .description = "Percent. Macca after a won battle, with difficulty custom.",
            .minimum = minGainScale, .maximum = maxGainScale, .originalNumber = originalPercent,
            .page = SettingPage::difficulty, .step = 10, .format = NumberFormat::percent, .menuLabel = "MACCA GAIN",
            .help = {"Battle macca. Only with difficulty custom.", "戦闘で得るマッカ（％）。難しさがカスタムのときだけ使います"},
            .isUsed = usesCustomDifficulty, .getUnusedValue = getPresetMoneyGain, .makeUsed = startCustomDifficulty,
            .field = [](Config &c, u32) -> void * { return &c.play.moneyGain; }},
        {.key = "play.encounter_rate", .type = SettingType::number, .label = "Encounter rate",
            .description = "Percent. Random encounters per step, with difficulty custom.",
            .minimum = minGainScale, .maximum = maxGainScale, .originalNumber = originalPercent,
            .page = SettingPage::difficulty, .step = 10, .format = NumberFormat::percent, .menuLabel = "ENCOUNTER RATE",
            .help = {"Encounters per step. Only with difficulty custom.", "敵との遭遇の多さ（％）。難しさがカスタムのときだけ使います"},
            .isUsed = usesCustomDifficulty, .getUnusedValue = getPresetEncounterRate, .makeUsed = startCustomDifficulty,
            .field = [](Config &c, u32) -> void * { return &c.play.encounterRate; }},
        {.key = "online.auto_update", .type = SettingType::flag, .label = "Automatic updates",
            .description = "At start, looks for a newer release on GitHub, downloads it, checks its signature and "
                           "asks to restart; a later quit installs it too. Release builds only.",
            .page = SettingPage::online, .menuLabel = "AUTO UPDATE", .menuValues = offOnValues,
            .help = {"Looks for a new version at start. Applies at the next start.",
                "スタートのときに新しいバージョンを調べます。次のスタートから"},
            .field = [](Config &c, u32) -> void * { return &c.online.autoUpdate; }},
        {.key = "online.crash_reports", .type = SettingType::flag, .label = "Crash reports",
            .description = crashReportContents,
            .page = SettingPage::online, .menuLabel = "CRASH REPORTS", .menuValues = offOnValues,
            .help = {"Sends crash data to the developer. Applies at the next start.",
                "ゲームが止まったときの記録を送ります。次のスタートから"},
            .field = [](Config &c, u32) -> void * { return &c.online.crashReports; }},
        {.key = "debug.console", .type = SettingType::flag, .label = "Console window",
            .description = "Windows: opens a console window that shows the log. Applies at the next start. A start "
                           "from a terminal prints the log there either way.",
            .field = [](Config &c, u32) -> void * { return &c.debug.console; }},
    });
    return rows;
}

std::string formatToml(const toml::table &table) {
    std::ostringstream text;
    text << toml::toml_formatter(table);
    return text.str();
}

std::string_view getGroup(std::string_view key) { return key.substr(0, key.find('.')); }
std::string_view getName(std::string_view key) { return key.substr(key.find('.') + 1); }

std::string quote(std::string_view text) {
    std::string out = "\"";
    for (const char c : text) {
        if (c == '"' || c == '\\')
            out += '\\';
        out += c;
    }
    return out + '"';
}

// Sets a number, clamped to the setting's range.
// A number in the setting's range; with a zero name, 0 stays and the rest is clamped to the minimum and maximum.
s64 clampNumber(const Setting &setting, s64 value) {
    return setting.zeroName && value == 0 ? 0 : std::clamp<s64>(value, setting.minimum, setting.maximum);
}

void setNumber(Config &config, const Setting &setting, s64 value) {
    const s64 clamped = clampNumber(setting, value);
    if (clamped != value)
        logWarning("setting %s: %s is outside %u-%u, using %s", setting.key, std::to_string(value).c_str(),
            getLowest(setting), setting.maximum, std::to_string(clamped).c_str());
    getField<u32>(config, setting) = static_cast<u32>(clamped);
}

std::string setChoice(Config &config, const Setting &setting, std::string_view name) {
    const auto found = std::ranges::find(setting.choices, name);
    if (found == setting.choices.end())
        return std::string("setting ") + setting.key + ": unknown value " + std::string(name);
    getField<u8>(config, setting) = static_cast<u8>(found - setting.choices.begin());
    return {};
}

// Reads one settings file value into config. @return an error message, empty on success
std::string readValue(Config &config, const Setting &setting, const toml::node &node) {
    const std::string wrongType = std::string("setting ") + setting.key + ": wrong type";
    switch (setting.type) {
    case SettingType::flag:
        if (const auto value = node.value<bool>()) {
            getField<bool>(config, setting) = *value;
            return {};
        }
        return wrongType;
    case SettingType::number:
        if (const auto value = node.value<s64>()) {
            setNumber(config, setting, *value);
            return {};
        }
        if (setting.zeroName && node.value<std::string>() == setting.zeroName) {
            getField<u32>(config, setting) = 0;
            return {};
        }
        return wrongType;
    case SettingType::choice:
        if (const auto value = node.value<std::string>())
            return setChoice(config, setting, *value);
        return wrongType;
    case SettingType::text:
        if (const auto value = node.value<std::string>()) {
            getField<std::string>(config, setting) = *value;
            return {};
        }
        return wrongType;
    case SettingType::list: {
        const toml::array *array = node.as_array();
        if (!array)
            return wrongType;
        std::vector<std::string> items;
        for (const toml::node &item : *array) {
            const auto value = item.value<std::string>();
            if (!value)
                return wrongType;
            items.push_back(*value);
        }
        getField<std::vector<std::string>>(config, setting) = std::move(items);
        return {};
    }
    }
    return wrongType;
}
}

std::span<const Setting> getSettings() {
    static const std::vector<Setting> settings = makeSettings();
    return settings;
}

const Setting *findSetting(std::string_view key) {
    for (const Setting &setting : getSettings())
        if (key == setting.key)
            return &setting;
    return nullptr;
}

bool isOriginalValue(const Setting &setting, u32 value) {
    if (setting.type == SettingType::number)
        return setting.originalNumber != 0 && value == setting.originalNumber;
    return value < 32 && (setting.originalChoices >> value & 1) != 0;
}

std::string getValueHelp(const Setting &setting, u32 value, bool japanese) {
    std::string text;
    if (value < setting.valueHelp.size()) {
        const MenuText &help = setting.valueHelp[value];
        text = japanese ? help.ja : help.en;
    }
    if (isOriginalValue(setting, value))
        text += japanese || !text.empty() ? (japanese ? originalMark.ja : originalMark.en) : originalMark.en + 1;
    return text;
}

bool isPresetSetting(const Setting &setting) {
    const std::string_view key = setting.key;
    if (key == "language.text")
        return false;
    return setting.page == SettingPage::gameplay || setting.page == SettingPage::difficulty ||
        setting.page == SettingPage::render || key == "display.vsync" || key == "display.integer_scale" ||
        key == "display.brightness" || key == "display.overscan_crop" || key == "display.screen_filter" ||
        key == "input.rumble";
}

namespace {
Config makePresetConfig(Preset preset) {
    Config config;
    if (preset == Preset::original) {
        config.display.vsync = false;
        config.display.screenFilter = ScreenFilter::nearest;
        config.render.internalScale = 1;
        config.render.dithering = Dithering::original;
        config.render.geometryPrecision = GeometryPrecision::original;
        config.render.textureFiltering = TextureFiltering::nearest;
        config.render.frameInterpolation = false;
        config.render.widescreen = Widescreen::off;
        config.render.wideFov = originalPercent;
        config.input.rumble = Rumble::off;
        config.play.saveStates = false;
        config.play.autosave = false;
        config.play.defaultNames = false;
        config.play.fixBreakingBugs = false;
        config.play.fixBehaviourBugs = false;
    }
    return config;
}
}

void applyPreset(Config &config, Preset preset) {
    const Config values = makePresetConfig(preset);
    for (const Setting &setting : getSettings())
        if (isPresetSetting(setting))
            copySettingValue(config, values, setting);
}

std::optional<Preset> findPreset(const Config &config) {
    for (const Preset preset : {Preset::vanillaPlus, Preset::original}) {
        const Config values = makePresetConfig(preset);
        if (std::ranges::all_of(getSettings(), [&](const Setting &setting) {
                return !isPresetSetting(setting) || getSettingNumber(config, setting) == getSettingNumber(values, setting);
            }))
            return preset;
    }
    return std::nullopt;
}

std::string setSetting(Config &config, const Setting &setting, std::string_view text) {
    switch (setting.type) {
    case SettingType::flag:
        if (text == "true" || text == "false") {
            getField<bool>(config, setting) = text == "true";
            return {};
        }
        break;
    case SettingType::number: {
        if (setting.zeroName && text == setting.zeroName) {
            getField<u32>(config, setting) = 0;
            return {};
        }
        s64 value = 0;
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
        if (error == std::errc() && end == text.data() + text.size()) {
            setNumber(config, setting, value);
            return {};
        }
        break;
    }
    case SettingType::choice:
        return setChoice(config, setting, text);
    case SettingType::text:
        getField<std::string>(config, setting) = std::string(text);
        return {};
    case SettingType::list: {
        std::vector<std::string> items;
        for (std::string_view rest = text; !rest.empty();) {
            const std::size_t comma = rest.find(',');
            items.emplace_back(rest.substr(0, comma));
            rest = comma == std::string_view::npos ? std::string_view() : rest.substr(comma + 1);
        }
        getField<std::vector<std::string>>(config, setting) = std::move(items);
        return {};
    }
    }
    return std::string("setting ") + setting.key + ": malformed value " + std::string(text);
}

std::string formatSettingValue(const Config &config, const Setting &setting) {
    switch (setting.type) {
    case SettingType::flag: return getField<bool>(config, setting) ? "true" : "false";
    case SettingType::number: {
        const u32 value = getField<u32>(config, setting);
        return setting.zeroName && value == 0 ? quote(setting.zeroName) : std::to_string(value);
    }
    case SettingType::choice: return quote(setting.choices[getField<u8>(config, setting)]);
    case SettingType::text: return quote(getField<std::string>(config, setting));
    case SettingType::list: {
        std::string out = "[";
        for (const std::string &item : getField<std::vector<std::string>>(config, setting))
            out += (out.size() > 1 ? ", " : "") + quote(item);
        return out + "]";
    }
    }
    return {};
}

bool isShowingUnusedValue(const Config &config, const Setting &setting) {
    return setting.getUnusedValue && setting.isUsed && !setting.isUsed(config);
}

u32 getShownNumber(const Config &config, const Setting &setting) {
    return isShowingUnusedValue(config, setting) ? setting.getUnusedValue(config) : getSettingNumber(config, setting);
}

u32 getSettingNumber(const Config &config, const Setting &setting) {
    switch (setting.type) {
    case SettingType::flag: return getField<bool>(config, setting);
    case SettingType::number: return getField<u32>(config, setting);
    case SettingType::choice: return getField<u8>(config, setting);
    default: return 0;
    }
}

u32 stepSettingNumber(const Setting &setting, u32 value, s32 delta) {
    if (setting.stops.empty())
        return static_cast<u32>(std::clamp<s64>(static_cast<s64>(value) + delta * static_cast<s64>(setting.step),
            getLowest(setting), setting.maximum));
    // A value between stops steps to the next one in that direction; below the first stop is the lowest (zero).
    if (delta > 0) {
        const auto next = std::ranges::upper_bound(setting.stops, value);
        return next != setting.stops.end() ? *next : value;
    }
    const auto previous = std::ranges::lower_bound(setting.stops, value);
    return previous != setting.stops.begin() ? *std::prev(previous) : getLowest(setting);
}

void setSettingNumber(Config &config, const Setting &setting, u32 value) {
    switch (setting.type) {
    case SettingType::flag: getField<bool>(config, setting) = value != 0; break;
    case SettingType::number: getField<u32>(config, setting) = static_cast<u32>(clampNumber(setting, value)); break;
    case SettingType::choice:
        getField<u8>(config, setting) = static_cast<u8>(std::min<std::size_t>(value, setting.choices.size() - 1));
        break;
    default: break;
    }
}

void copySettingValue(Config &to, const Config &from, const Setting &setting) {
    switch (setting.type) {
    case SettingType::text: getField<std::string>(to, setting) = getField<std::string>(from, setting); break;
    case SettingType::list:
        getField<std::vector<std::string>>(to, setting) = getField<std::vector<std::string>>(from, setting);
        break;
    default: setSettingNumber(to, setting, getSettingNumber(from, setting)); break;
    }
}

std::string readSettingsFile(const std::string &path, Config &config) {
    std::error_code missing;
    if (!std::filesystem::exists(path, missing))
        return {};
    toml::parse_result parsed = toml::parse_file(path);
    if (!parsed) {
        std::ostringstream message;
        message << path << ": " << parsed.error();
        return message.str();
    }
    toml::table unknown;
    for (auto &&[group, node] : parsed.table()) {
        const toml::table *keys = node.as_table();
        if (!keys) {
            logWarning("%s: unknown key %s, kept", path.c_str(), std::string(group.str()).c_str());
            unknown.insert(group, node);
            continue;
        }
        for (auto &&[name, value] : *keys) {
            const std::string key = std::string(group.str()) + "." + std::string(name.str());
            const Setting *setting = findSetting(key);
            if (!setting) {
                logWarning("%s: unknown key %s, kept", path.c_str(), key.c_str());
                if (!unknown.contains(group.str()))
                    unknown.insert(group, toml::table());
                unknown[group].as_table()->insert(name, value);
                continue;
            }
            if (std::string error = readValue(config, *setting, value); !error.empty())
                return path + ": " + error;
            if (key == "online.crash_reports")
                config.onlineAsked = true;
        }
    }
    config.settingsUnknown = unknown.empty() ? std::string() : formatToml(unknown);
    return {};
}

std::string formatSettingsFile(const Config &config) {
    // Unknown keys go back where they were: top-level values first, a group's values in its table, other tables last.
    toml::table unknown;
    if (!config.settingsUnknown.empty())
        if (toml::parse_result parsed = toml::parse(config.settingsUnknown))
            unknown = std::move(parsed.table());
    const auto takeValues = [](toml::table &table) {
        toml::table values;
        for (auto it = table.begin(); it != table.end();)
            if (it->second.is_table())
                ++it;
            else {
                values.insert(it->first, std::move(it->second));
                it = table.erase(it);
            }
        return values;
    };
    const char *unknownComment = "# Keys this version does not know, kept as they were.\n";
    std::string out = std::string("# ") + appName +
        " settings. Every value of the original game is marked (original).\n"
        "# Changes apply while the game runs; --GROUP.KEY=VALUE on the command line overrides a value.\n";
    if (const toml::table values = takeValues(unknown); !values.empty())
        out += unknownComment + formatToml(values) + '\n';
    for (const char *group : groupOrder) {
        out += std::string("\n[") + group + "]\n";
        std::string_view previousDescription;
        for (const Setting &setting : getSettings()) {
            if (getGroup(setting.key) != group)
                continue;
            // Rows that share a description (the bindings) get it once, above the first.
            const bool shared = &setting != &getSettings().back() && (&setting)[1].description == std::string_view(setting.description);
            if (setting.description != previousDescription)
                out += shared ? std::string("# ") + setting.description + '\n'
                              : std::string("# ") + setting.label + ": " + setting.description + '\n';
            previousDescription = setting.description;
            for (u32 i = 0; i < setting.choices.size(); i++)
                out += std::string("#   ") + setting.choices[i] + ": " + getValueHelp(setting, i, false) + '\n';
            if (setting.type == SettingType::flag && setting.originalChoices)
                out += std::string("#   ") + (isOriginalValue(setting, 1) ? "true" : "false") + originalMark.en + '\n';
            if (setting.type == SettingType::number) {
                out += std::string("#   ") + (setting.zeroName ? std::string(setting.zeroName) + ", " : std::string()) + std::to_string(setting.minimum) +
                    " to " + std::to_string(setting.maximum);
                if (setting.originalNumber)
                    out += ", " + std::to_string(setting.originalNumber) + originalMark.en;
                out += '\n';
            }
            out += std::string(getName(setting.key)) + " = " + formatSettingValue(config, setting) + '\n';
        }
        if (toml::table *keys = unknown[group].as_table()) {
            if (const toml::table values = takeValues(*keys); !values.empty())
                out += unknownComment + formatToml(values) + '\n';
            if (keys->empty())
                unknown.erase(group);
        }
    }
    if (!unknown.empty())
        out += std::string("\n") + unknownComment + formatToml(unknown) + '\n';
    return out;
}

std::string writeSettingsFile(const std::string &path, const Config &config) {
    const std::string temporary = path + ".tmp";
    std::error_code error;
    std::filesystem::create_directories(std::filesystem::path(path).parent_path(), error);
    {
        std::ofstream file(temporary, std::ios::binary | std::ios::trunc);
        file << formatSettingsFile(config);
        file.flush();
        if (!file)
            return "can't write " + temporary;
    }
    std::filesystem::rename(temporary, path, error);
    if (error)
        return "can't replace " + path + ": " + error.message();
    return {};
}

std::string createSettingsFile(const std::string &path) {
    std::error_code error;
    if (path.empty() || std::filesystem::exists(path, error))
        return {};
    return writeSettingsFile(path, Config());
}
}
