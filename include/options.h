#pragma once
/* The options screen's port pages. The game's CONFIG task (cfgProc) runs every page:
   src/options.c draws a port page from the OptionsView that src/options.cpp fills each frame. C units include a2c.h
   first. */

#define OPTIONS_PAGE_CONFIG 0       /* the game's own page; port page p is 1 + smt::SettingPage p */
#define OPTIONS_SHOWN_ROWS 7        /* rows above EXIT; a page with more scrolls */
#define OPTIONS_LABEL_SIZE 17       /* 16 characters */
#define OPTIONS_VALUE_SIZE 19       /* < NAME > around 14 characters */
#define OPTIONS_SHOWN_VALUES 3      /* values side by side */
#define OPTIONS_NAME_SIZE 17        /* a page name for the heading */
#define OPTIONS_HELP_SIZE 89        /* Japanese: 22 x 4 large font codes */
#define OPTIONS_HELP_LINES 3        /* English: 3 lines of 33 ASCII characters (mode 0) */
#define OPTIONS_HELP_LINE_SIZE 34
#define OPTIONS_NONE 0xFF

/* What cfgProc does after a port page's input. */
#define OPTIONS_CLOSE_NONE 0
#define OPTIONS_CLOSE_SAVE 1        /* EXIT: the game saves the CONFIG page and closes */
#define OPTIONS_CLOSE_CANCEL 2      /* Square: closes, the CONFIG page unsaved; port changes stay */

/* The help box's language. */
#define OPTIONS_LANGUAGE_JA 0
#define OPTIONS_LANGUAGE_EN 1

#ifdef __cplusplus
#include "config.h"
#include "settings.h"
#include <span>
#include <vector>
namespace smt {
#endif

/* A shown row: label and value texts in ASCII mode 2, upper case. */
typedef struct OptionsViewRow {
    char label[OPTIONS_LABEL_SIZE];
    char values[OPTIONS_SHOWN_VALUES][OPTIONS_VALUE_SIZE];
    u8 valueCount;  /* values side by side in columns of 144 / count px; 1: one value in the whole column */
    u8 chosen;      /* the value drawn as chosen, OPTIONS_NONE for none */
    u8 unused;      /* another setting's value leaves this one unused: the row draws grey */
    u8 pad;
} OptionsViewRow;

/* A frame of the screen. Integers and characters only, so marked C and C++ share the layout. */
typedef struct OptionsView {
    u32 page;                                 /* OPTIONS_PAGE_CONFIG or a port page */
    char name[OPTIONS_NAME_SIZE];             /* the port page's name, upper case */
    u8 rowCount;                              /* rows shown above EXIT */
    u8 cursor;                                /* the shown row under the cursor, OPTIONS_SHOWN_ROWS on EXIT */
    u8 language;                              /* OPTIONS_LANGUAGE_ */
    OptionsViewRow rows[OPTIONS_SHOWN_ROWS];
    u16 upMark[2], downMark[2];               /* large font ▲ ▼ when rows are above or below, else empty */
    u8 exitHelp;                              /* Japanese EXIT help: the game's own text */
    u8 sound;                                 /* sndPlaySeq id to play, 0 none */
    u8 close;                                 /* OPTIONS_CLOSE_ */
    u8 pad;
    u16 help[OPTIONS_HELP_SIZE];              /* Japanese: the row's help, large font codes */
    u16 valueHelp[OPTIONS_HELP_SIZE];         /* Japanese: the value's help, on the line after the row's help */
    char helpLines[OPTIONS_HELP_LINES][OPTIONS_HELP_LINE_SIZE];  /* English: word wrapped */
} OptionsView;

#ifdef __cplusplus
enum class MenuLanguage : u8 { ja = OPTIONS_LANGUAGE_JA, en = OPTIONS_LANGUAGE_EN };

/// A row of a port page.
enum class OptionsRowKind : u8 { setting, preset, pageDefaults, allDefaults };
struct OptionsRow {
    OptionsRowKind kind;
    const Setting *setting = nullptr;
};

/// A port page's rows: its settings in table order, then DEFAULTS; the first port page starts with PRESET and ends with
/// ALL DEFAULTS.
std::vector<OptionsRow> getOptionsRows(SettingPage page);

/// The options screen on the game thread: the page, cursor and settings the rows show, edited by the pad.
struct OptionsScreen {
    Config config;               ///< the settings the rows show and edit
    Config opened;               ///< the settings when the screen opened
    MenuLanguage language = MenuLanguage::ja;
    bool configPage = true;      ///< the game's CONFIG page comes first (not when opened from the title)
    u32 page = OPTIONS_PAGE_CONFIG;
    std::vector<OptionsRow> rows;  ///< the port page's rows
    u32 cursor = 0;              ///< index into rows; rows.size() is EXIT
    u32 top = 0;                 ///< the first shown row
    bool asking = false;         ///< a DEFAULTS row asks YES or NO
    u32 answer = 0;              ///< index into defaultsValues
    std::vector<const Setting *> changed;  ///< settings the last update changed
    bool isOpen = false;         ///< open, until the game's CONFIG task closes it
    double refreshRate = 0;      ///< of the window's display; with V-Sync, FPS caps it shows unevenly are stepped over

    void open(const Config &settings, bool withConfigPage, MenuLanguage menuLanguage);
    /// One frame: pageStep -1 (L1), 1 (R1) or 0; button and dir as cfgReadPad gives them. Fills view.
    void update(s32 button, s32 dir, s32 pageStep, OptionsView &view);
    /// MESSAGE SPEED changed on the CONFIG page: QUICK is text speed fast, NORMAL normal.
    void setMessageSpeed(bool quick);
    /// The cursor row's value as the driver logs it: a setting's number, YES (0) or NO (1) while asking, else -1.
    s32 getCursorValue() const;
    /// Settings whose value differs from when the screen opened.
    std::vector<const Setting *> getChangedSinceOpen() const;
};

/// The game thread's options screen is open.
bool isOptionsOpen();
struct Runtime;
/// Writes the changed settings' values in `from` into the settings file over its own values, so command-line values
/// stay out of it; `by` names the writer in the log.
void writeSettings(Runtime &runtime, const Config &from, std::span<const Setting *const> changed, const char *by);
/// Alt+Enter: windowed goes borderless, borderless and fullscreen go windowed. The window thread applies it at its
/// next event; the settings file keeps it.
ScreenMode toggleScreenMode(Runtime &runtime);
}
#else
u32 smtOpenOptions(u32 withConfigPage);
void smtUpdateOptions(s32 button, s32 dir, s32 pageStep, u32 view);
void smtSetMessageSpeed(u32 quick);
void smtCloseOptions(void);
s32 smtGetOptionsPage(void);
s32 smtGetOptionsRow(void);
s32 smtGetOptionsValue(void);
void smtToggleScreenMode(void);
#endif
