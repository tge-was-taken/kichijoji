/* The options screen's port pages (docs/settings.md, stage 4): the game's CONFIG task (cfgProc) stays the screen,
   and call redirects (redirect.tsv) give it the port pages. src/options.cpp edits the settings and fills the view;
   this unit draws it with the game's routines. Linked into game.o, so it uses game names. */
#include "a2c.h"
#include "a2c_prototypes.h"
#include "font.h"
#include "options.h"
#include "play.h"

/* cfgReadPad's values: pad bits 12-15 and 4-7; L1 and R1 are bits 10 and 11. */
#define CFG_BUTTON_NONE (-1)
#define CFG_BUTTON_CIRCLE 13
#define CFG_BUTTON_SQUARE 15
#define CFG_DIR_NONE (-1)
#define PAD_BIT_L1 10
#define PAD_BIT_R1 11
#define CFG_SOUND_MOVE 1
#define CFG_EXIT_ROW 7
#define CFG_MSG_TEXT_EXIT_HELP 771

/* The game's layout (cfgInitRows, cfgDraw, cfgProc). */
#define ROW_Y 32
#define ROW_H 16
#define ROW_W 288
#define ROW_X 16
#define LABEL_X 27
#define VALUE_X 160
#define VALUE_W 144
#define ASCII_SMALL_W 8   /* mode 2: 8x10 */
#define ASCII_SMALL_H 10
#define ASCII_MODE_HELP 0 /* 8x16 */
#define ASCII_MODE_ROW 2
#define ASCII_HELP_H 16
#define DRAW_OT 12
#define HELP_X 28
#define HELP_Y 165
#define HELP_LARGE_LINE_CHARS 22
#define HELP_LARGE_LINE_H 12
#define HELP_ENGLISH_LINE_H 14
#define FONT_MODE_LARGE 5
#define COLOR_LABEL 0
#define COLOR_OTHER_VALUE 1
#define COLOR_UNUSED 1
#define COLOR_CHOSEN 4
#define COLOR_CHOSEN_CURSOR 5
/* The heading box's L1 and R1 marks, and the scroll marks at the right end of the EXIT row. */
#define MARK_Y 19
#define MARK_L1_X 24
#define MARK_R1_X 280
#define SCROLL_MARK_Y 146
#define SCROLL_UP_X 268
#define SCROLL_DOWN_X 284

static struct {
    OptionsView view;
    u32 active;          /* smtOpenOptions took the screen: the port pages show */
    u32 portOnly;        /* opened from the title: no CONFIG page, its values are in the save */
    cfgWork_t *work;
    s16 configRow;       /* the CONFIG page's cursor row while a port page shows */
    u16 msgSpeed;        /* MESSAGE SPEED as last seen, to pass a change to play.text_speed */
    u16 heading[OPTIONS_NAME_SIZE];
} options;

static const char markL1[] = "L1";
static const char markR1[] = "R1";
static const char exitLabel[] = "EXIT";
/* The English patch font's arrows (bytes 0x87 and 0x88), two bytes each so the text ends on a zero code. */
static const char englishUpMark[2] = "\x87";
static const char englishDownMark[2] = "\x88";

static s16 getTextLength(const char *text)
{
    s16 length = 0;
    while (text[length])
        length++;
    return length;
}

static s16 getCodeCount(const u16 *codes)
{
    s16 count = 0;
    while (codes[count])
        count++;
    return count;
}

static s16 getCentre(s16 start, s16 width, s16 inner) { return start + ((width - inner) >> 1); }

static void drawRowText(const char *text, s16 x, s16 rowY, s16 color)
{
    fontDrawAscii((u16 *)text, x, rowY + ((ROW_H - ASCII_SMALL_H) >> 1), (s16)(((color & 0xF) << 8) | ASCII_MODE_ROW),
        DRAW_OT);
}

/* MESSAGE SPEED shows play.text_speed: NORMAL for normal, QUICK otherwise. */
static void setMessageSpeedRow(cfgWork_t *work)
{
    work->msgSpeed = smtGetTextSpeed() != TEXT_SPEED_NORMAL;
    options.msgSpeed = work->msgSpeed;
}

s32 cfgLoadPages(cfgWork_t *work)
{
    s32 result = cfgLoad(work);
    options.work = work;
    options.view.page = OPTIONS_PAGE_CONFIG;
    options.configRow = 0;
    options.active = smtOpenOptions(!options.portOnly);
    if (options.active && options.portOnly) {
        work->cursorRow = CFG_EXIT_ROW;
        smtUpdateOptions(CFG_BUTTON_NONE, CFG_DIR_NONE, 0, A2C_ADDR(&options.view));
    } else if (options.active) {
        setMessageSpeedRow(work);
    }
    return result;
}

/* The title's CONFIG: cfgOpen with the port pages only. */
tskTask_t *cfgOpenPortPages(u32 prio)
{
    options.portOnly = 1;
    tskTask_t *task = cfgOpen(prio);
    options.portOnly = 0;
    /* The screen's task reads the pad this frame too: without this the Circle that chose CONFIG steps PRESET. */
    padClearState(0);
    return task;
}

/* A port page takes the pad: the game sees no input but the close (Circle on EXIT as its own EXIT row, Square). */
s32 cfgReadPadPages(s16 *button, s16 *dir)
{
    s32 result = cfgReadPad(button, dir);
    if (!options.active)
        return result;
    cfgWork_t *work = options.work;
    s16 row = work->cursorRow;
    u32 before = options.view.page;
    s32 pageStep = padTestTrigger(0, PAD_BIT_L1) ? -1 : padTestTrigger(0, PAD_BIT_R1) ? 1 : 0;
    smtUpdateOptions(*button, *dir, pageStep, A2C_ADDR(&options.view));
    u32 page = options.view.page;
    if (page != before) {
        if (before == OPTIONS_PAGE_CONFIG) {
            options.configRow = work->cursorRow;
            work->cursorRow = CFG_EXIT_ROW;
        } else if (page == OPTIONS_PAGE_CONFIG) {
            work->cursorRow = options.configRow;
            setMessageSpeedRow(work);
        }
        /* cfgProc plays the move sound when the row changed. */
        if (work->cursorRow == row)
            sndPlaySeq(CFG_SOUND_MOVE);
        *button = CFG_BUTTON_NONE;
        *dir = CFG_DIR_NONE;
        return result;
    }
    if (page == OPTIONS_PAGE_CONFIG)
        return result;
    if (options.view.sound)
        sndPlaySeq(options.view.sound);
    *button = options.view.close == OPTIONS_CLOSE_SAVE     ? CFG_BUTTON_CIRCLE
              : options.view.close == OPTIONS_CLOSE_CANCEL ? CFG_BUTTON_SQUARE
                                                           : CFG_BUTTON_NONE;
    *dir = CFG_DIR_NONE;
    return result;
}

/* The heading: a port page's name in the small font. */
u16 *cfgGetPageHeading(s32 id)
{
    if (!options.active || options.view.page == OPTIONS_PAGE_CONFIG)
        return msgGetText1(id);
    u32 i = 0;
    if (smtEnglishText) {
        /* The English patch draws text as ASCII bytes, its headings in title case ("Config"). */
        char *heading = (char *)options.heading;
        for (; options.view.name[i] && i + 1 < OPTIONS_NAME_SIZE; i++) {
            char c = options.view.name[i];
            heading[i] = i > 0 && options.view.name[i - 1] != ' ' && c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c;
        }
        heading[i] = heading[i + 1] = 0;
        return options.heading;
    }
    for (; options.view.name[i] && i + 1 < OPTIONS_NAME_SIZE; i++) {
        char c = options.view.name[i];
        options.heading[i] = c >= 'A' && c <= 'Z' ? FONT_LETTER(c) : FONT_SPACE;
    }
    options.heading[i] = 0;
    return options.heading;
}

static void drawHelp(void)
{
    const OptionsView *view = &options.view;
    /* The English patch changed the 8x16 ASCII glyphs; its own font takes ASCII bytes. */
    if (view->language == OPTIONS_LANGUAGE_EN && smtEnglishText) {
        for (s16 line = 0; line < OPTIONS_HELP_LINES; line++)
            fontDrawString((u16 *)view->helpLines[line], HELP_X, HELP_Y + HELP_ENGLISH_LINE_H * line, FONT_MODE_LARGE, 0,
                HELP_LARGE_LINE_CHARS, DRAW_OT);
        return;
    }
    if (view->language == OPTIONS_LANGUAGE_EN) {
        for (s16 line = 0; line < OPTIONS_HELP_LINES; line++)
            fontDrawAscii((u16 *)view->helpLines[line], HELP_X, HELP_Y + ASCII_HELP_H * line, ASCII_MODE_HELP,
                DRAW_OT);
        return;
    }
    if (view->exitHelp) {
        fontDrawString(msgGetText1(CFG_MSG_TEXT_EXIT_HELP), HELP_X, HELP_Y, FONT_MODE_LARGE, 0,
            HELP_LARGE_LINE_CHARS, DRAW_OT);
        return;
    }
    /* The large font has no line break code: the value's help is a second text on the next free line. */
    s16 lines = (getCodeCount(view->help) + HELP_LARGE_LINE_CHARS - 1) / HELP_LARGE_LINE_CHARS;
    fontDrawString((u16 *)view->help, HELP_X, HELP_Y, FONT_MODE_LARGE, 0, HELP_LARGE_LINE_CHARS, DRAW_OT);
    fontDrawString((u16 *)view->valueHelp, HELP_X, HELP_Y + HELP_LARGE_LINE_H * lines, FONT_MODE_LARGE, 0,
        HELP_LARGE_LINE_CHARS, DRAW_OT);
}

static void drawRow(cfgWork_t *work, u32 index, s16 blinkColor)
{
    const OptionsViewRow *row = &options.view.rows[index];
    u32 cursor = options.view.cursor == index;
    s16 rowY = ROW_Y + ROW_H * (s16)index;
    drawRowText(row->label, work->rows[index].box.x + (LABEL_X - ROW_X), rowY,
        cursor ? blinkColor : row->unused ? COLOR_UNUSED : COLOR_LABEL);
    if (row->valueCount) {
        s16 width = VALUE_W / row->valueCount;
        for (u32 i = 0; i < row->valueCount; i++) {
            s16 color = i != row->chosen || row->unused ? COLOR_OTHER_VALUE
                        : cursor                         ? COLOR_CHOSEN_CURSOR
                                                         : COLOR_CHOSEN;
            const char *value = row->values[i];
            drawRowText(value, getCentre(VALUE_X + width * (s16)i, width, ASCII_SMALL_W * getTextLength(value)), rowY,
                color);
        }
    }
    winBoxDrawMode3(A2C_ADDR(&work->rows[index]));
}

/* The port pages draw in cfgDraw's place; every page gets the L1 and R1 marks in the heading box. */
void cfgDrawPages(cfgWork_t *work)
{
    if (!options.active) {
        cfgDraw(work);
        return;
    }
    s16 markMode = (COLOR_LABEL << 8) | ASCII_MODE_ROW;
    fontDrawAscii((u16 *)markL1, MARK_L1_X, MARK_Y, markMode, DRAW_OT);
    fontDrawAscii((u16 *)markR1, MARK_R1_X, MARK_Y, markMode, DRAW_OT);
    if (options.view.page == OPTIONS_PAGE_CONFIG) {
        cfgDraw(work);
        if (work->msgSpeed != options.msgSpeed) {
            options.msgSpeed = work->msgSpeed;
            smtSetMessageSpeed(work->msgSpeed);
        }
        return;
    }
    s16 blinkColor = (s16)cfgGetBlinkColor(work);
    for (u32 i = 0; i < options.view.rowCount; i++)
        drawRow(work, i, blinkColor);
    /* A page with fewer rows keeps the empty boxes, as the CONFIG page draws them. */
    for (u32 i = options.view.rowCount; i < OPTIONS_SHOWN_ROWS; i++)
        winBoxDrawMode3(A2C_ADDR(&work->rows[i]));
    s16 exitY = ROW_Y + ROW_H * CFG_EXIT_ROW;
    drawRowText(exitLabel, getCentre(ROW_X, ROW_W, ASCII_SMALL_W * getTextLength(exitLabel)), exitY,
        options.view.cursor == OPTIONS_SHOWN_ROWS ? blinkColor : COLOR_LABEL);
    winBoxDrawMode3(A2C_ADDR(&work->rows[CFG_EXIT_ROW]));
    const u16 *upMark = options.view.upMark, *downMark = options.view.downMark;
    if (smtEnglishText) {
        upMark = upMark[0] ? (const u16 *)englishUpMark : upMark;
        downMark = downMark[0] ? (const u16 *)englishDownMark : downMark;
    }
    fontDrawString((u16 *)upMark, SCROLL_UP_X, SCROLL_MARK_Y, FONT_MODE_LARGE, 0, 0, DRAW_OT);
    fontDrawString((u16 *)downMark, SCROLL_DOWN_X, SCROLL_MARK_Y, FONT_MODE_LARGE, 0, 0, DRAW_OT);
    drawHelp();
}

/* Every close writes the settings file. */
void cfgKillPages(tskTask_t *task)
{
    if (options.active) {
        smtCloseOptions();
        options.active = 0;
    }
    tskKill(task);
}
