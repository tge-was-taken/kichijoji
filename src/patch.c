/* Game functions replaced by marked C (replace.tsv kind patch). Linked into game.o, so they use game names as the
   translations do. */
#include "a2c.h"
#include "a2c_prototypes.h"
#include "bug.h"
#include "font.h"
#include "hooks.h"
#include "play.h"
#include "rumble.h"

extern u8 hudSetInfoPanelLayout_tbl[];
extern u8 hudState[];
extern u8 hudInfoSlideFuncs[];
extern u8 hudInfoPanelMode[];
extern u8 _ramsize[];
extern u8 msgTalkCloseStep[];
extern u8 scnState[];
extern u8 scnLocation[];
extern u8 OverlaySlots[];
extern u8 _stacksize[];
extern u8 smtData_heap[];
extern u8 _SsNrpnState[];
extern u8 _SsInit_tbl[];
void spuSetCommonWords(u32 table);
extern u8 VBLANK_MINUS[];
extern u8 _snd_openflag[];
extern u8 _snd_ev_flag[];
extern u8 winMenuInputState[];
extern u8 msgWinMode[];
extern u8 msgWinDrawState[];
extern u8 msgWinTimer[];
extern u8 dngWork[];
extern u8 dngChestMsgBuf[];
extern u8 dngChestMenuBuf[];
extern u8 dngFloorMsgBuf[];
extern u8 dngFloorMenuBuf[];
extern u8 dngPartyMenuBuf[];
extern u8 m2dWork[];
extern u8 dngViewMasks[];
extern u8 animShakeStep_tbl1[];
extern u8 btAtkWork[];
extern u8 btAtkStatusHit[];
u32 smtEndFrame(void);
s32 smtGetWideMargin(void);
void smtTakeBattleSnapshot(void);
void smtRestoreBattleSnapshot(void);
void smtEndDraw(void);
void smtBeforePadUpdate(void);
u32 smtHasScript(void);
extern const struct A2cBlock smtTable_blocks[];
extern const u32 smtTable_blockCount;
#ifdef SMT_ENGLISH
extern u8 smtData_enpatch[];
extern u8 smtImage_enpatch[];
extern u8 str_DungeonSleep[];
#endif
extern u8 smtImage_data0000[];
extern u8 smtImage_data0001[];
extern u8 smtImage_data0002[];
extern u8 smtImage_data0003[];
extern u8 smtImage_data0004[];
extern u8 smtImage_data0005[];
extern u8 smtImage_data0006[];
extern u8 smtImage_data0007[];

/* hudSetInfoPanelLayout indexes a 48-byte stack copy of its layout table by 24 * scnGetMode() + 6 * panel. Outside a
   scene (mode 0xFF, hudPanelModeNone) and in the dreams (modes 2-4, hudDreamPanelLayout) the entry lies past the
   table, and the panel keeps its position and speed. The rest of the call is the original. */
void hudSetInfoPanelLayout(s32 p0)
{
    u32 work = A2C_MEM(u32, A2C_MEM(u32, A2C_ADDR(hudState), 0xC), 0x34);
    u32 mode = (u32)scnGetMode();
    u32 at = mode * 24 + (u32)p0 * 6;
    if (at <= 0x30 - 6) {
        u32 entry = A2C_ADDR(hudSetInfoPanelLayout_tbl) + at;
        A2C_MEM(u16, work, 0x120) = A2C_MEM(u16, entry, 0);
        A2C_MEM(u16, work, 0x122) = A2C_MEM(u16, entry, 2);
        A2C_MEM(u16, work, 0x124) = A2C_MEM(u16, entry, 4);
    }
    A2C_MEM(u8, work, 0x126) = 0;
    A2C_MEM(u8, work, 0x127) = 0;
    A2C_MEM(u8, work, 0x128) = 0;
    A2C_MEM(u8, work, 0x129) = (u8)mode;
    u32 task = A2C_MEM(u32, A2C_ADDR(hudState), 0xC);
    A2C_MEM(u32, task, 0) = mode == 0 ? A2C_ADDR(hudUpdateAreaNamePanel) : mode == 1 ? A2C_ADDR(hudUpdateCompassPanel) : 0;
}

/* The PS1 indexes a stack copy of hudInfoSlideFuncs and calls a stack word for panels past its 4 entries; those are
   ignored (hudPanelModeRange). */
void hudSetInfoPanelMode(s32 p0)
{
    if (A2C_MEM(u8, A2C_ADDR(hudState), 0x1C) != 0)
        return;
    u32 work = A2C_MEM(u32, A2C_MEM(u32, A2C_ADDR(hudState), 0xC), 0x34);
    u32 scene = (u32)scnGetMode() & 0xFF;
    u32 previous = A2C_MEM(u8, A2C_ADDR(hudInfoPanelMode), 0) & 0xF;
    if (previous != (u32)p0 || A2C_MEM(u8, work, 0x129) != scene) {
        if (p0 == 4 || p0 == 0xF || (u32)p0 > 3)
            return;
        hudSetInfoPanelLayout(p0);
        u32 slide = A2C_MEM(u32, A2C_ADDR(hudInfoSlideFuncs), (u32)p0 * 4);
        A2C_FUNC(s32 (*)(tskTask_t *), slide, 0x80023288u)((tskTask_t *)A2C_PTR(A2C_MEM(u32, A2C_ADDR(hudState), 0xC)));
    }
    u32 mode = A2C_MEM(u8, A2C_ADDR(hudInfoPanelMode), 0);
    A2C_MEM(u8, A2C_ADDR(hudInfoPanelMode), 0) = (u8)((mode & 0xF) << 4 | ((u32)p0 & 0xF));
}

/* The dungeon floor effect and party menu messages format and print through dngFloorMsgBuf, dngFloorMenuBuf and
   dngPartyMenuBuf, which nothing sets: the PS1 uses kernel RAM at 0. The port points all three at one text buffer
   (dngMenuTextNull). The chest trap message goes through dngChestMsgBuf and dngChestMenuBuf, also never set
   (dngChestTextNull), so they point at the same buffer. */
static u16 dngMenuText[512] SMT_GAME_DATA;

/* InitGame with the heap the PS1 gets, 80125800 up to the stack: the original derives its base from
   the overlay image size, which on the host does not land in the heap block. */
tskTask_t *InitGame(void)
{
    sysInit();
    A2C_MEM(u32, A2C_ADDR(dngChestMsgBuf), 0) = A2C_ADDR(dngMenuText);
    A2C_MEM(u32, A2C_ADDR(dngChestMenuBuf), 0) = A2C_ADDR(dngMenuText);
    A2C_MEM(u32, A2C_ADDR(dngFloorMsgBuf), 0) = A2C_ADDR(dngMenuText);
    A2C_MEM(u32, A2C_ADDR(dngFloorMenuBuf), 0) = A2C_ADDR(dngMenuText);
    A2C_MEM(u32, A2C_ADDR(dngPartyMenuBuf), 0) = A2C_ADDR(dngMenuText);
    A2C_MEM(u32, A2C_ADDR(_ramsize), 0) = 0x200000;
    A2C_MEM(u32, A2C_ADDR(_stacksize), 0) = 0x8000;
    memInit((memBlock_t *)A2C_ADDR(smtData_heap), 0xD2800);
    tskInitSystem((tskFunc_t)A2C_ADDR(sysStepRandom), 0);
    VSyncCallback((s32)A2C_ADDR(sysVSyncCallback));
    DrawSyncCallback((s32)A2C_ADDR(sysDrawSyncCallback));
    SetDispMask(1);
    VSync(0);
    tskTask_t *task = InitTasks();
#ifdef SMT_ENGLISH
    /* The English EXE ends with a tail call that reserves the heap the patch's file was loaded into. */
    if (smtEnglishText)
        return (tskTask_t *)memAlloc(A2C_MEM(s32, A2C_ADDR(str_DungeonSleep), 4));
#endif
    return task;
}

#ifdef SMT_ENGLISH
/* The English patch's entry (src/enpatch.tsv patch row), which fileProcessRleTimPack_en calls once it copied the
   patch's encrypted file over the block. The block's image holds the decrypted patch with host pointers. */
/* The patch file's load (src/enpatch.tsv redirect row): its destination constant names enPatchStart's code on the
   host, so the copy goes to the block. */
void *enLoadPatchFile(void *p0, const void *p1, s32 p2)
{
    for (u32 i = 0; i < smtTable_blockCount; i++) {
        if (smtTable_blocks[i].host != smtData_enpatch)
            continue;
        if ((u32)p2 > smtTable_blocks[i].size)
            a2cBadJump((u32)p2, 0x8001A3A8u);
        memcpy(smtData_enpatch, p1, (u32)p2);
    }
    return p0;
}

void enPatchStart(void)
{
    for (u32 i = 0; i < smtTable_blockCount; i++) {
        if (smtTable_blocks[i].host != smtData_enpatch)
            continue;
        for (u32 j = 0; j < smtTable_blocks[i].size; j += 4)
            A2C_MEM(u32, A2C_ADDR(smtData_enpatch), j) = A2C_MEM(u32, A2C_ADDR(smtImage_enpatch), j);
    }
    EnterCriticalSection();
    FlushCache();
    enPatchInit();
}
#endif

/* msgCloseTalk reads its message task's work word before testing the task. With no task the PS1 reads kernel RAM at
   80000034 and, at close step 1, kernel RAM at that word plus the page wait offset; the port tests the task first
   (msgCloseTalkNoTask). The English patch moves the halfword step 1 tests. */
tskTask_t *msgCloseTalk(uniTalkWork_t *p0)
{
    const u32 pageWait = smtEnglishText ? 0x543E : 0x78F8;
    u32 slot = A2C_ADDR(p0);
    u32 task = A2C_MEM(u32, slot, 0);
    u32 work = task ? A2C_MEM(u32, task, 0x34) : 0;
    u32 step = A2C_MEM(u8, A2C_ADDR(msgTalkCloseStep), 0);
    if (step == 1) {
        if (task && A2C_MEM(s16, work, pageWait) == 1)
            return 0;
    } else if (step != 2) {
        if (step == 0 && task) {
            msgStartScroll((msgWork_t *)A2C_PTR(work));
            A2C_MEM(u8, A2C_ADDR(msgTalkCloseStep), 0) = (u8)(step + 1);
            return 0;
        }
        return (tskTask_t *)A2C_PTR(1);
    }
    tskKill((tskTask_t *)A2C_PTR(task));
    A2C_MEM(u32, slot, 0) = 0;
    A2C_MEM(u8, A2C_ADDR(msgTalkCloseStep), 0) = 0;
    return (tskTask_t *)A2C_PTR(1);
}

/* msgBoxSetText compares the box's text with the new one. A save from a terminal hands its message box back with the
   text cleared (savFree), and the terminal's next step compares against it: the PS1 reads kernel RAM from 0. A box
   without text takes the new text (msgBoxTextNull). */
s32 msgBoxSetText(msgBoxWork_t *p0, u16 *p1)
{
    u32 box = A2C_ADDR(p0);
    u32 text = A2C_MEM(u32, box, 392);
    if (text && msgTextEqual((u16 *)A2C_PTR(text), p1))
        return 0;
    A2C_MEM(u16, box, 408) = 1;
    A2C_MEM(u32, box, 392) = A2C_ADDR(p1);
    return 1;
}

/* ragInfoProc's title length (redirect.tsv). The gem list opens the spirit info without a title, and the title comes
   once Rag's message closes: the PS1 measures a text at kernel RAM 0, and fontDrawString draws nothing for it. A
   missing title measures 0 (ragInfoTitleNull). */
s16 ragGetTitleLen(u16 *text)
{
    return text ? msgTextLen(text) : 0;
}

/* The English patch's ragInfoProc measures the title's width instead (enpatch.tsv). */
s32 ragGetTitleWidth(s32 text)
{
    return text ? sub_80129478(text) : 0;
}

/* savCloseMsg clears a halfword at task + 60 before tskKill tests the task. With no message task the PS1 writes
   kernel RAM at 8000003C, which is not read again; the write is dropped. */
s32 savCloseMsg(savWork_t *p0)
{
    u32 work = A2C_ADDR(p0);
    u32 task = A2C_MEM(u32, work, 764);
    A2C_MEM(u32, work, 752) = 0;
    if (task)
        A2C_MEM(u16, task, 60) = 0;
    tskKill((tskTask_t *)A2C_PTR(task));
    A2C_MEM(u32, work, 764) = 0;
    return 1;
}

/* enmPicShake starts the hit shake of an enemy picture. A battle resumed after a round handed back to the event
   (op 55 0) can hit an enemy whose picture task has no work: the PS1 writes the shake fields to kernel RAM
   800001B0-800001F6, which is not read again (measured on Redux, event 22:28); the writes are dropped. */
/* evtPicSetRgb sets a picture's color through its work. BtUpdateTask keeps the event's background picture from the
   battle start; an event that ends or kills the picture during the battle leaves it a task without work, and the PS1
   writes kernel RAM 800000B0. The write is dropped (evtPicSetRgbNoWork). */
void *evtPicSetRgb(tskTask_t *p0, u32 p1)
{
    u32 work = A2C_MEM(u32, A2C_ADDR(p0), 0x34);
    if (work)
        A2C_MEM(u32, work, 0xB0) = p1;
    return (void *)A2C_PTR(work);
}

/* Event ops 45 (fade) and 46 (solid CLUT) work on a picture slot without testing it. An empty slot (no picture
   shown) reads through the null task on the PS1; the port skips the slot (evtPicSlotEmpty). */
void code_t_45sptn(evtWork_t *p0)
{
    u32 work = A2C_ADDR(p0);
    u32 value = A2C_MEM(u32, work, 100);
    u32 task = A2C_MEM(u32, work, 440 + (value & 0x7F) * 4);
    if (!task)
        return;
    if (value & 0x80)
        picFadeRgb((tskTask_t *)A2C_PTR(task), A2C_MEM(u8, work, 104), A2C_MEM(u32, work, 108), A2C_MEM(u32, work, 112));
    else
        picFade((tskTask_t *)A2C_PTR(task), A2C_MEM(u8, work, 104), (s32)A2C_MEM(u32, work, 108));
}

void code_t_46plwb(evtWork_t *p0)
{
    u32 work = A2C_ADDR(p0);
    u32 value = A2C_MEM(u32, work, 100);
    u32 slot = (u32)((s32)value >> 4);
    u16 color = (value & 0xF) == 1 ? 0xFFFF : (u16)(value & 0xF);
    u32 task = slot & 8 ? A2C_MEM(u32, work, 476 + (slot & 7) * 4) : A2C_MEM(u32, work, 440 + slot * 4);
    if (!task)
        return;
    if (slot & 8)
        enmPicSetSilhouette((tskTask_t *)A2C_PTR(task), (s16)color);
    else
        picSetClutSolid((tskTask_t *)A2C_PTR(task), color);
}

/* enmPicShake reads its task's work word before testing the task. A battle hit on an enemy whose picture task is
   empty (enemyPics 0) goes through a null task: the PS1 reads kernel RAM at 80000034 (0) and skips the shake
   (enmPicShakeNoTask). */
s32 enmPicShake(tskTask_t *p0, u32 p1)
{
    u32 work = p0 ? A2C_MEM(u32, A2C_ADDR(p0), 0x34) : 0;
    if (work) {
        A2C_MEM(u16, work, 432) = A2C_MEM(u16, work, 492);
        A2C_MEM(u16, work, 434) = A2C_MEM(u16, work, 494);
        A2C_MEM(u32, work, 436) = 0;
        A2C_MEM(u32, work, 488) = p1;
        A2C_MEM(u8, work, 502) = 2;
    }
    return 2;
}

/* The winMenuWork_t fields winMenuInputProc uses, at their IDB offsets. */
typedef struct {
    s16 textColor;
    u16 rowHeight;
    s16 rows;
    s16 top;
    s16 count;
    u8 unused10[6];
    u16 titleHeight;
    u8 unused18[6];
    u32 itemTexts;
    u8 unused28[8];
    s16 cursorRow;
    s16 cursor;
    s16 result;
    s16 inputOn;
    s16 finished;
    s16 autoBarSize;
    s16 noCancel;
    s16 keepOpen;
    s16 useStates;
    s16 shown;
    s16 startCursor;
    s16 skipEmptyRows;
    s16 openInstant;
    s16 playSe;
    s16 playResultSe;
    s16 cursorVisible;
    s16 altCancel;
    s16 cancelButton15;
    u8 unused72[6];
    u8 hasScrollBar;
    u8 unused79[3];
    u16 x;
    u16 y;
    u16 w;
    u16 h;
    u8 unused90[10];
    u32 boxTask;
    u32 listArg;
    u32 cursorTask;
    u32 barBgTask;
    u32 barFrameTask;
} MenuWork;
_Static_assert(SMT_OFFSETOF(MenuWork, itemTexts) == 24 && SMT_OFFSETOF(MenuWork, hasScrollBar) == 78
                   && SMT_OFFSETOF(MenuWork, barFrameTask) == 116,
               "MenuWork layout");

#define TASK_WORK(task) A2C_MEM(u32, (task), 0x34)

/* The item word winMenuInputProc tests. A null list reads kernel RAM from address 0 on the PS1, where every measured
   word is nonzero; the port counts the item as set (winMenuItemsNull). */
static u32 readMenuItem(const MenuWork *work, s16 index)
{
    if (!work->itemTexts)
        return 1;
    return A2C_MEM(u32, work->itemTexts, index * 4);
}

/* A price text formatted through a text pointer shopListClearTexts has just zeroed: the PS1 writes it to kernel RAM
   0-7. The list writes its prices into its own work right after, so the write is dropped. */
static s32 formatNullPrice(s32 dst, const char *format, s32 value)
{
    if (dst == 0)
        return 0;
    return sprintf(dst, format, value);
}

/* shopAntiqueListCreate's first four sprintf calls ("%7d", redirect.tsv, shopAntiquePriceNull). */
s32 shopFormatPrice(s32 dst, const char *format, ...)
{
    SMT_VA_LIST args;
    SMT_VA_START(args, format);
    s32 value = SMT_VA_ARG(args, s32);
    SMT_VA_END(args);
    return formatNullPrice(dst, format, value);
}

/* shopSellListCreate's sprintf in its first loop ("%7ld", redirect.tsv, shopSellPriceNull), once per bag item. */
s32 shopFormatSellPrice(s32 dst, const char *format, ...)
{
    SMT_VA_LIST args;
    SMT_VA_START(args, format);
    s32 value = SMT_VA_ARG(args, s32);
    SMT_VA_END(args);
    return formatNullPrice(dst, format, value);
}

/* shopListClearTexts' clear of the price text pointers (redirect.tsv, shopSellListLong): all that a sell list of a full
   bag fills, not the first 64, so none keeps a pointer into the last list's freed work. */
#define SHOP_PRICE_TEXT_COUNT 256
void shopClearPriceTexts(void *texts, s32 size)
{
    (void)size;
    bzero(texts, SHOP_PRICE_TEXT_COUNT * 4);
}

/* MIPS div with the compiler's checks: break at pc for a zero divisor, at pc + 0x18 for overflow. */
static s32 divideChecked(s32 numerator, s32 divisor, u32 pc)
{
    if (divisor == 0)
        a2cBreak(pc);
    if (divisor == -1 && numerator == (s32)0x80000000u)
        a2cBreak(pc + 0x18);
    return numerator / divisor;
}

/* After a choice or cancel: hides the cursor and scroll bar and closes the menu unless it stays open. */
static void closeMenu(tskTask_t *task, MenuWork *work, u32 cursorWork, u32 barFrameWork)
{
    if (work->keepOpen != 0)
        return;
    A2C_MEM(u16, cursorWork, 6) = 0;
    A2C_MEM(u16, barFrameWork, 288) = 0;
    winMenuStartClose(task);
}

/* winMenuInputProc with the item read through a null item list replaced by the measured kernel word. */
s32 winMenuInputProc(tskTask_t *p0)
{
    MenuWork *work = (MenuWork *)A2C_PTR(TASK_WORK(A2C_ADDR(p0)));
    u32 cursorWork = TASK_WORK(work->cursorTask);
    u32 boxWork = TASK_WORK(work->boxTask);
    u32 barBgWork = TASK_WORK(work->barBgTask);
    u32 barFrameWork = TASK_WORK(work->barFrameTask);
    s16 lastTop = (s16)((u16)work->count - (u16)work->rows);

    A2C_MEM(u16, barBgWork, 160) = (u16)(work->x + work->w - 8);
    A2C_MEM(u16, barBgWork, 162) = (u16)(work->y - work->titleHeight + 11);
    A2C_MEM(u16, boxWork, 600) = work->x;
    A2C_MEM(u16, boxWork, 602) = (u16)(work->y - work->titleHeight);
    A2C_MEM(u16, barFrameWork, 282) = (u16)(work->x + work->w - 7);
    A2C_MEM(u16, cursorWork, 0) = (u16)(work->x + 4);
    if (work->autoBarSize == 1) {
        A2C_MEM(u16, boxWork, 606) = (u16)(work->h + 5);
        A2C_MEM(u16, barBgWork, 166) = (u16)(work->h + 4);
        u32 rowsHeight = (u32)(work->rows * (s16)work->rowHeight);
        s32 numerator = (s32)((u32)A2C_MEM(s16, boxWork, 606) * rowsHeight);
        s32 listHeight = work->count * (s16)work->rowHeight;
        A2C_MEM(u16, barFrameWork, 288) = (u16)divideChecked(numerator, listHeight, 0x80066B74);
        work->keepOpen = 1;
    }
    if (work->inputOn == 1) {
        if (padTestRepeat(0, 4)) {
            A2C_MEM(u16, A2C_ADDR(winMenuInputState), 0) = 0;
            if (work->hasScrollBar == 1 ? work->cursorRow != 0 || work->top != 0 : work->count != 1)
                winMenuPlaySe(p0, 1);
            work->cursorRow--;
        } else if (padTestRepeat(0, 6)) {
            A2C_MEM(u16, A2C_ADDR(winMenuInputState), 0) = 0;
            if (work->hasScrollBar == 1 ? work->cursorRow != work->rows - 1 || work->top != lastTop : work->count != 1)
                winMenuPlaySe(p0, 1);
            work->cursorRow++;
        } else if (padTestRepeat(0, 10) && work->hasScrollBar == 1) {
            if (work->cursorRow != 0) {
                work->cursorRow = 0;
                winMenuPlaySe(p0, 1);
            } else {
                work->top = (s16)(work->top - work->rows);
                if (work->top < 0)
                    work->top = 0;
                else
                    winMenuPlaySe(p0, 1);
            }
        } else if (padTestRepeat(0, 11) && work->hasScrollBar == 1) {
            if (work->cursorRow != work->rows - 1) {
                work->cursorRow = (s16)(work->rows - 1);
                winMenuPlaySe(p0, 1);
            } else {
                work->top = (s16)(work->top + work->rows);
                if (lastTop < work->top)
                    work->top = lastTop;
                else if (work->shown != 0 && work->playSe != 0)
                    winMenuPlaySe(p0, 1);
            }
        }

        if (work->hasScrollBar == 1) {
            if (work->cursorRow < 0) {
                work->cursorRow = 0;
                work->top = (s16)(work->top - 1);
                if (work->top < 0)
                    work->top = 0;
            }
            if (work->rows - 1 < work->cursorRow) {
                work->cursorRow = (s16)(work->rows - 1);
                work->top = (s16)(work->top + 1);
                if (lastTop < work->top)
                    work->top = lastTop;
            }
        } else if (work->startCursor == 1) {
            if (work->cursorRow < 0)
                work->cursorRow = (s16)(work->rows - 1);
            if (work->rows - 1 < work->cursorRow)
                work->cursorRow = 0;
        } else {
            if (work->cursorRow < 0)
                work->cursorRow = 0;
            if (work->rows - 1 < work->cursorRow)
                work->cursorRow = (s16)(work->rows - 1);
        }

        s16 cursor = (s16)(work->top + work->cursorRow);
        work->cursor = cursor;
        if (readMenuItem(work, cursor) == 0 && work->skipEmptyRows == 1 && work->cursorRow > 0) {
            work->cursor = (s16)(cursor - 1);
            work->cursorRow--;
        }

        A2C_MEM(u16, cursorWork, 2) = (u16)(work->y + (u32)(u16)work->cursorRow * work->rowHeight + 5);
        u32 topHeight = (u32)(u16)work->top * work->rowHeight;
        u32 listHeight = (u32)(u16)work->count * work->rowHeight;
        s32 barRange = (s16)(A2C_MEM(u16, boxWork, 606) - 0x16);
        s32 numerator = (s32)((u32)barRange * (u32)(s32)(s16)topHeight);
        s32 offset = divideChecked(numerator, (s16)listHeight, 0x80066F8C);
        A2C_MEM(u16, barFrameWork, 284) = (u16)(work->y + offset - work->titleHeight + 11);

        if (padTestTrigger(0, 13)) {
            work->result = 1;
            if (work->playResultSe != 0)
                winMenuPlaySe(p0, 2);
            closeMenu(p0, work, cursorWork, barFrameWork);
        } else if ((padTestTrigger(0, 14) || padTestTrigger(0, 15)) && work->noCancel == 0) {
            work->result = 0;
            if (work->altCancel == 1 && padTestTrigger(0, 15))
                work->result = 2;
            if (padTestTrigger(0, 15)) {
                work->cancelButton15 = 1;
                if (work->playResultSe != 0)
                    winMenuPlaySe(p0, 4);
            } else if (work->playResultSe != 0) {
                winMenuPlaySe(p0, 3);
            }
            closeMenu(p0, work, cursorWork, barFrameWork);
        } else {
            work->cancelButton15 = 0;
            work->result = -1;
        }
    }
    winMenuDrawItems(p0, work->rows);
    return winMenuDrawCursor(p0, 1);
}

/* The address of scnState (0), scnLocation (1) or OverlaySlots (2), for crash reports. */
u32 smtTable_getStateAddress(u32 which)
{
    return which == 0 ? A2C_ADDR(scnState) : which == 1 ? A2C_ADDR(scnLocation) : A2C_ADDR(OverlaySlots);
}

u32 smtIsQuitAsked(void);
void smtAnswerQuit(u32 quit);
static a2c_bool isQuitShown(void);
static void runQuitFrame(u32 script);
static void countTextSkipHold(void);
static void updateBattleRetry(void);
static void updateSaveState(void);
static void updateAutosave(void);
static void updateAutosaveBoot(void);
static void setAutosavePending(void);
static void updateExpertMode(void);
static void drawOverlays(void);
static void addWideHud(void);
static void setWideViewMasks(a2c_bool wide);
static void setPacketArea(a2c_bool wide);

/* GameLoop, which ends after the frame the runtime counts last so that main returns. With a driver script (design
   2.4) the driver's hooks take the padUpdate and VSync(2) calls, as Redux's driver patches them. */
void GameLoop(void)
{
    u32 script = smtHasScript();
    for (;;) {
        if (smtIsQuitAsked() || isQuitShown()) {
            runQuitFrame(script);
            if (smtEndFrame())
                return;
            continue;
        }
        updateBattleRetry();
        updateSaveState();
        updateAutosave();
        updateAutosaveBoot();
        updateExpertMode();
        smtBeforePadUpdate();
        if (script)
            driver_pad_update();
        else
            padUpdate();
        countTextSkipHold();
        gfxBeginFrame();
        setWideViewMasks(smtGetWideMargin() != 0);
        setPacketArea(smtGetWideMargin() != 0);
        tskRunAll();
        addWideHud();
        drawOverlays();
        UpdateFileRequests();
        DrawSync(0);
        smtEndDraw();
        if (script)
            driver_vblank(2);
        else
            VSync(2);
        tskFreeKilled();
        sndFreeOldBanks();
        gfxEndFrame();
        gfxSwapPrimBuf();
        if (smtEndFrame())
            return;
    }
}

/* The event command that jumps to procedure args[1] when args[0] >= a random byte. With a driver script the driver
   gives the roll, as Redux's driver patches the D1RandGet call. */
s32 evtCmdIfRand(evtWork_t *work)
{
    u32 roll = smtHasScript() ? (u32)driver_event_rand() : (u32)D1RandGet();
    if ((u32)work->args[0] < roll)
        return (s32)roll;
    u16 pc = work->procs[work->args[1]];
    work->nextPc = pc;
    work->pc = pc;
    return pc;
}

/* evtRunScript's command call (redirect.tsv). With a driver script the driver sees each command's pc, as Redux's
   driver patches the call. */
s32 evtExecDriverCmd(evtWork_t *work)
{
    return smtHasScript() ? driver_event_cmd((u8 *)work) : evtExecCmd(work);
}

/* BtTalkRun's talk script start (redirect.tsv). With a driver script the driver may start another procedure, as
   Redux's driver patches the call. */
void evtStartDriverTalk(evtWork_t *work, EventFileId file, s16 proc, s32 mode, s32 hud)
{
    if (smtHasScript())
        driver_talk_start((u8 *)work, file, proc, mode, hud);
    else
        evtStartScript(work, file, proc, mode, hud);
}

/* D1EncEnmGet's row entry roll (redirect.tsv). With a driver script the driver gives it, as Redux's driver patches
   the call. */
s32 D1EncGetDriverRand(void)
{
    return smtHasScript() ? driver_encount_rand() : D1RandGet();
}

/* dngCheckEncount's expert encounter roll (redirect.tsv). With a driver script the driver may pass it, as Redux's
   driver patches the call. */
s32 D1EncCheckDriverRoll(s32 level, s32 attr)
{
    return smtHasScript() ? driver_encount_roll(level, attr) : D1EncRollChk(level, attr);
}

/* BtAtkEemyAct's action roll (redirect.tsv). With a driver script the driver may pick it (port only). */
s32 D1DevGetDriverAct(DemonId demon)
{
    return smtHasScript() ? driver_enemy_act((s32)demon) : D1DevActGet(demon);
}

/* lvupAllocProc's down test (redirect.tsv). With a driver script the driver answers, as Redux's driver patches it. */
s32 lvupTestDown(s32 port, s32 bit)
{
    return smtHasScript() ? driver_lvup_down(port, bit) : padTestRepeat(port, bit);
}

/* evtTypeProc writes its draw mode at the free prim pointer and sets the pointer back to it (redirect.tsv). */
void evtTypeSetPrimPtr(void *prim)
{
    gfxSetPrimPtr(FIX_BUG(evtTypeDrawModeUnreserved) ? (u8 *)prim + sizeof(DR_MODE) : prim);
}

/* libsnd SsInit with its table copy into the SPU registers handed to the spu service. */
s32 _SsInit(void)
{
    spuSetCommonWords(A2C_ADDR(_SsInit_tbl));
    _SsVmInit(24);
    for (u32 i = 0; i < 32 * 16 * 4; i += 4)
        A2C_MEM(u32, A2C_ADDR(_SsNrpnState), i) = 0;
    A2C_MEM(u32, A2C_ADDR(VBLANK_MINUS), 0) = 60;
    A2C_MEM(u32, A2C_ADDR(_snd_openflag), 0) = 0;
    A2C_MEM(u32, A2C_ADDR(_snd_ev_flag), 0) = 0;
    return 60;
}

/* An overlay finished loading: the block of overlay `id` is reset from its image (the disc file, filled at startup), which also
   clears its bss, then the slot is recorded. The id comes from the request, not from the window's bytes. */
s32 OnOverlayLoaded(s32 p0)
{
    u32 id = (u32)A2C_MEM(s16, p0, 14);
    u32 slot = A2C_MEM(u16, p0, 4);
    u32 image;
    switch (id) {
    case 0: image = A2C_ADDR(smtImage_data0000); break;
    case 1: image = A2C_ADDR(smtImage_data0001); break;
    case 2: image = A2C_ADDR(smtImage_data0002); break;
    case 3: image = A2C_ADDR(smtImage_data0003); break;
    case 4: image = A2C_ADDR(smtImage_data0004); break;
    case 5: image = A2C_ADDR(smtImage_data0005); break;
    case 6: image = A2C_ADDR(smtImage_data0006); break;
    case 7: image = A2C_ADDR(smtImage_data0007); break;
    default: a2cBadJump(id, 0x80019000);
    }
    for (u32 i = 0; i < smtTable_blockCount; i++) {
        if (smtTable_blocks[i].overlay != (s32)id)
            continue;
        u32 host = A2C_ADDR(smtTable_blocks[i].host);
        for (u32 j = 0; j < smtTable_blocks[i].size; j += 4)
            A2C_MEM(u32, host, j) = A2C_MEM(u32, image, j);
    }
    s32 result = smtHasScript() ? driver_overlay_loaded((s32)id, (s32)slot) : SetOverlaySlot((s32)id, (s32)slot);
#ifdef SMT_ENGLISH
    /* The English EXE's tail call: the patch's hook, with the id SetOverlaySlot leaves in a0. */
    if (smtEnglishText)
        return enOnOverlayLoaded((s32)id);
#endif
    return result;
}

/* Battle speed (docs/settings.md). Standard calls the game's own functions as the original does. */
#define CFG_MSG_SPEED_QUICK 1
#define CFG_BATTLE_EFFECT_OFF 1
#define MSG_WIN_MODE_WAIT 1      /* the text, then a wait for a button */
#define MSG_WIN_MODE_NO_WAIT 2   /* the text at once and no wait: the game's auto battle messages */
#define MSG_WIN_READ_FRAMES 15  /* max: frames (0.5 s at 30 fps) a finished message stays before it goes on */
#define ANIM_PLAYER 0x320        /* animWork_t player: s16 frame, s16 tick, s16 frameCount */
#define ANIM_SKIP_STEPS 0x10000

/* msgWinUpdate's message speed: quick above standard, wherever the game's battle message speed applies. */
s32 msgGetBattleMsgSpeed(void)
{
    return smtGetBattleSpeed() != BATTLE_SPEED_STANDARD ? CFG_MSG_SPEED_QUICK : cfgGetBattleMsgSpeed();
}

/* BtAtk_Attack's and BtAtkMsgSelect's battle effect switch: off at skip (no attack animation, no flash). */
s32 btGetBattleEffect(void)
{
    return smtGetBattleSpeed() == BATTLE_SPEED_SKIP ? CFG_BATTLE_EFFECT_OFF : cfgGetBattleEffect();
}

/* BtMsgWaitProc's message window update. A message that waits for a button goes on by itself: at max once it has
   been shown MSG_WIN_READ_FRAMES (counted in msgWinTimer, which only quick-less typing uses), at skip at once. */
s32 btUpdateMsgWin(void)
{
    BattleSpeed speed = smtGetBattleSpeed();
    s16 *mode = &A2C_MEM(s16, A2C_ADDR(msgWinMode), 0);
    if (*mode == MSG_WIN_MODE_WAIT) {
        if (speed == BATTLE_SPEED_SKIP)
            *mode = MSG_WIN_MODE_NO_WAIT;
        else if (speed == BATTLE_SPEED_MAX && A2C_MEM(s16, A2C_ADDR(msgWinDrawState), 0) != 0 &&
                 ++A2C_MEM(u16, A2C_ADDR(msgWinTimer), 0) >= MSG_WIN_READ_FRAMES)
            *mode = 0;
    }
    return msgWinUpdate();
}

/* The player of the battle animation that runs (the enemy's entrance or an attack effect), 0 when none. */
static u32 battleAnimPlayer;

/* BattleOpen's and BtAtk_Attack's animCreate: records the animation for animAdvanceFrames. */
tskTask_t *btCreateAnim(u32 fileId, u16 x, u16 y, u8 ot, u32 prio)
{
    tskTask_t *task = animCreate(fileId, x, y, ot, prio);
    battleAnimPlayer = task ? TASK_WORK(A2C_ADDR(task)) + ANIM_PLAYER : 0;
    return task;
}

/* animUpdateTask's frame step: the battle animation steps 2 (fast), 4 (max) or all (skip) ticks a frame. */
void animAdvanceFrames(struct animPlayer_t *player)
{
    static const u32 steps[] = {1, 2, 4, ANIM_SKIP_STEPS};
    u32 address = A2C_ADDR(player);
    animAdvanceFrame(player);
    if (address != battleAnimPlayer)
        return;
    for (u32 i = 1; i < steps[smtGetBattleSpeed()] && A2C_MEM(s16, address, 0) < A2C_MEM(s16, address, 4); i++)
        animAdvanceFrame(player);
    if (A2C_MEM(s16, address, 0) >= A2C_MEM(s16, address, 4))
        battleAnimPlayer = 0;
}

/* Text speed (docs/settings.md). Normal and fast read as the game's message speed option (cfgMsgSpeed 0 and 1) does;
   instant is fast plus scrolls in one frame. Battle messages read cfgBattleMsgSpeed and follow battle speed. */
#define MSG_WAIT_MODE_TYPED 1       /* msgOpen's speed: one character a frame; 0 shows the text up to the prompt */
#define TEXT_SKIP_HOLD_FRAMES 10    /* frames (a third of a second) Circle is held before messages skip */
#define PAD_BIT_CIRCLE 13
#define PAD_BIT_CROSS 14            /* the game's own typing skip: msgPrintProc shows the text whole while Cross is held */
#define MSG_WORK_PAD_RELEASED 0x78F0
#define MSG_WORK_PAGE_START 0x78F4  /* first line on screen */
#define MSG_WORK_PAGE_COUNT 0x78F6
#define MSG_WORK_PAD_TRIGGER 0x78FC
#define MSG_WORK_PAD_HELD 0x78FE

/* Frames Circle has been held, counted after each pad update. */
static u32 textSkipHeldFrames;

static void countTextSkipHold(void)
{
    textSkipHeldFrames = padTestHeld(0, PAD_BIT_CIRCLE) ? textSkipHeldFrames + 1 : 0;
}

/* msgOpenTalk's, savOpenMsg's and winTopMsgTask's message wait mode. */
s32 cfgGetTextWaitMode(void)
{
    return smtGetTextSpeed() == TEXT_SPEED_NORMAL ? MSG_WAIT_MODE_TYPED : 0;
}

/* msgWinUpdate's message speed outside battle (field menus). */
s32 msgGetTextSpeed(void)
{
    return smtGetTextSpeed() == TEXT_SPEED_NORMAL ? 0 : CFG_MSG_SPEED_QUICK;
}

/* msgRunTalk's pad read. While Circle is held the text shows whole (the game's Cross skip) and each prompt takes
   Circle, so the messages go on up to the next choice window, which reads the pad itself. */
tskTask_t *msgReadPadSkip(msgWork_t *work)
{
    tskTask_t *result = msgReadPad(work);
    u32 address = A2C_ADDR(work);
    if (textSkipHeldFrames >= TEXT_SKIP_HOLD_FRAMES) {
        A2C_MEM(u16, address, MSG_WORK_PAD_RELEASED) = 1;
        A2C_MEM(s16, address, MSG_WORK_PAD_HELD) = PAD_BIT_CROSS;
        A2C_MEM(s16, address, MSG_WORK_PAD_TRIGGER) = PAD_BIT_CIRCLE;
    }
    return result;
}

/* msgScrollProc's scroll step (3 pixels a frame): at instant the lines scroll away in one frame. */
s32 msgScrollText(msgWork_t *work, s16 lines)
{
    u32 address = A2C_ADDR(work);
    s32 result;
    do
        result = msgScroll(work, lines);
    while (smtGetTextSpeed() == TEXT_SPEED_INSTANT &&
           A2C_MEM(s16, address, MSG_WORK_PAGE_START) < A2C_MEM(s16, address, MSG_WORK_PAGE_COUNT));
    return result;
}

#define MSG_WORK_SIZE 0x792C
#define MSG_PAGE_SIZE 0xD70
#define MSG_PAGE_LINE_COUNT 0xD58
#define MSG_PAGE_LINES 0x48         /* the first line's s16 y; its last byte written is at + 7 */
#define MSG_LINE_SIZE 0x78

/* msgScroll's scroll of the current page (redirect.tsv). After the last page has scrolled away, a scroll box still
   open runs msgScroll each frame with the page index at or past the count: that page was never laid out and its line
   count is whatever the heap block held (msgScrollPastEnd). Original writes those lines while they stay in the work. */
s32 msgScrollCurrentPage(msgWork_t *work, s16 lines)
{
    u32 address = A2C_ADDR(work);
    s32 page = A2C_MEM(s16, address, MSG_WORK_PAGE_START);
    if (page < A2C_MEM(s16, address, MSG_WORK_PAGE_COUNT))
        return msgScrollPages(work, lines);
    if (FIX_BUG(msgScrollPastEnd) || page * MSG_PAGE_SIZE + MSG_PAGE_LINE_COUNT + 2 > MSG_WORK_SIZE)
        return 0;
    s32 count = A2C_MEM(s16, address, page * MSG_PAGE_SIZE + MSG_PAGE_LINE_COUNT);
    if (page * MSG_PAGE_SIZE + MSG_PAGE_LINES + count * MSG_LINE_SIZE > MSG_WORK_SIZE)
        return 0;
    return msgScrollPages(work, lines);
}

/* Movement speed (docs/settings.md). At fast the field's own animation steps run twice a frame, so a move covers
   the same counters in half the frames and ends through the game's own code (dngEndStep, m2dUpdateStep): squares,
   walls, step events and encounter checks are as at standard. Standard calls each function once, as the game does. */
#define TASK_FUNC 0x00
#define DNG_TASK 0x0000
#define DNG_DEST 0x5B78        /* dngPos_t (s16 x, y, z, dir): where the move ends */
#define DNG_POS 0x5B80         /* dngPos_t: the player */
#define DNG_POS_X 0
#define DNG_POS_Z 4
#define DNG_POS_DIR 6
#define DNG_SLIDE_KIND 0x5BA8  /* s16 the wall bump in progress, 0 when none */
#define DNG_BUSY 0x5BB2        /* s16 1 while a script command (dngDoCommand) or the turn to an encounter moves */
#define DNG_DOOR_FLAGS 0x5BB4  /* u8 bit 0 while a door opens (dngUpdateDoor) */
#define DNG_ANIM_FRAME 0x5BC0  /* s16 0 while a step or turn animates; then the frames after it */
#define DNG_DOOR_OPENING 1
#define M2D_SCROLL_COUNT 0x84E6 /* s16 frames left in the step's scroll, -1 when none runs */

static u32 getDngWork(void)
{
    return A2C_MEM(u32, A2C_ADDR(dngWork), 0);
}

/* True at fast for a move the pad started: dngMainProc runs the field (not an event, chest, lift or the turn before
   an encounter) and no script command moves the player. */
static a2c_bool isFastDngMove(void)
{
    u32 work = getDngWork();
    return smtGetMovementSpeed() == MOVEMENT_SPEED_FAST &&
           A2C_MEM(u32, A2C_MEM(u32, work, DNG_TASK), TASK_FUNC) == A2C_ADDR(dngMainProc) &&
           A2C_MEM(s16, work, DNG_BUSY) == 0;
}

static s16 getDngPos(u32 field)
{
    return A2C_MEM(s16, getDngWork(), DNG_POS + field);
}

static s16 getDngDest(u32 field)
{
    return A2C_MEM(s16, getDngWork(), DNG_DEST + field);
}

/* dngUpdate's door step: the door opens in half the frames. */
s32 dngAdvanceDoor(struct dngModel_t *door, dngWork_t *work)
{
    s32 result = dngUpdateDoor(door, work);
    if (isFastDngMove() && (A2C_MEM(u8, A2C_ADDR(work), DNG_DOOR_FLAGS) & DNG_DOOR_OPENING) != 0)
        result = dngUpdateDoor(door, work);
    return result;
}

/* dngUpdate's step along z and along x. The second call is made while the same step still animates; a step that has
   ended (dngEndStep set the square) or handed over (an encounter, an event) gets none. */
void dngAdvanceMoveZ(s16 dir)
{
    dngAnimMoveZ(dir);
    if (isFastDngMove() && A2C_MEM(s16, getDngWork(), DNG_ANIM_FRAME) == 0 && getDngPos(DNG_POS_Z) != getDngDest(DNG_POS_Z))
        dngAnimMoveZ(dir);
}

void dngAdvanceMoveX(s16 dir)
{
    dngAnimMoveX(dir);
    if (isFastDngMove() && A2C_MEM(s16, getDngWork(), DNG_ANIM_FRAME) == 0 && getDngPos(DNG_POS_Z) == getDngDest(DNG_POS_Z) &&
        getDngPos(DNG_POS_X) != getDngDest(DNG_POS_X))
        dngAnimMoveX(dir);
}

/* dngUpdate's turn step: the rotation and the pause after it (animFrame 1-4) both take half the frames. */
void dngAdvanceTurn(s16 dir)
{
    dngAnimTurn(dir);
    if (isFastDngMove() && getDngPos(DNG_POS_DIR) != getDngDest(DNG_POS_DIR))
        dngAnimTurn(dir);
}

/* dngUpdate's wall bump step. */
s32 dngAdvanceSlide(void)
{
    s32 result = dngAnimSlide();
    if (isFastDngMove() && A2C_MEM(s16, getDngWork(), DNG_SLIDE_KIND) != 0)
        result = dngAnimSlide();
    return result;
}

/* dngAnimMoveX's and dngAnimMoveZ's fade to black of a step through a door, and dngUpdateStepFade's fade back. */
void dngFadeOutStep(s32 rect, u8 frames)
{
    setAutosavePending();
    fadeOutBlackRect(rect, isFastDngMove() ? (u8)(frames / 2) : frames);
}

void dngFadeInStep(s32 rect, u8 frames)
{
    fadeInBlackRect(rect, isFastDngMove() ? (u8)(frames / 2) : frames);
}

/* FieldMapProc's step start: at fast the scroll's first frame also counts down one frame of the step, as
   m2dUpdateStep does before the step's last frame (7 frames left become 6, 3 become 2). */
s32 m2dStartStep(void)
{
    s32 result = m2dUpdateMove();
    s16 *count = &A2C_MEM(s16, A2C_MEM(u32, A2C_ADDR(m2dWork), 0), M2D_SCROLL_COUNT);
    if (smtGetMovementSpeed() == MOVEMENT_SPEED_FAST && *count > 1)
        (*count)--;
    return result;
}

/* FieldMapProc's scroll step: twice a frame at fast, the second only while the step has not ended. */
void m2dAdvanceStep(void)
{
    m2dUpdateStep();
    if (smtGetMovementSpeed() == MOVEMENT_SPEED_FAST && A2C_MEM(s16, A2C_MEM(u32, A2C_ADDR(m2dWork), 0), M2D_SCROLL_COUNT) > 0)
        m2dUpdateStep();
}

/* Retry battle (docs/settings.md). With the setting on, a battle start (the field's encounter, an event's battle)
   has the game state copied at the next frame start. A lost battle that leads to the game over then shows a Retry /
   Give up window in the game's own menu window: Retry puts the copy back at the next frame start, so the same battle
   starts again; Give up runs the game over. */
#define EVENT_BIT_NO_GAME_OVER 0xFE  /* bootStartGameOver: set, a lost battle goes on (the event's own loss) */
#define WIN_MENU_CURSOR 0x26         /* winMenuWork_t */
#define WIN_MENU_FINISHED 0x2C
#define WIN_MENU_NO_CANCEL 0x30
#define WIN_MENU_CURSOR_VISIBLE 0x42
#define WIN_MENU_USE_ASCII 0x4C      /* the selected row blinks */
#define WIN_MENU_KIND_SMALL 4        /* winYesNoCreate's window: the small font */
#define WIN_MENU_OT 4
#define WIN_MENU_PRIO 0xF000000u
#define RETRY_WINDOW_X 120
#define RETRY_WINDOW_Y 104
#define RETRY_WINDOW_W 80
#define RETRY_CHOICE_RETRY 0

static const u16 retryText[] = {FONT_LETTER('R'), FONT_LETTER('E'), FONT_LETTER('T'), FONT_LETTER('R'),
    FONT_LETTER('Y'), 0};
static const u16 giveUpText[] = {FONT_LETTER('G'), FONT_LETTER('I'), FONT_LETTER('V'), FONT_LETTER('E'), FONT_SPACE,
    FONT_LETTER('U'), FONT_LETTER('P'), 0};
/* The English font draws ASCII bytes, not the Japanese disc's small font codes. */
static const char retryTextEn[] = "Retry";
static const char giveUpTextEn[] = "Give up";

static struct {
    a2c_bool snapshotRequested;
    a2c_bool snapshotTaken;  /* of the battle that runs */
    u32 prompt;              /* the Retry / Give up window's task, 0 when none */
    u32 items[2];            /* the window's rows: game addresses of retryText and giveUpText */
} battleRetry;

static void requestBattleSnapshot(void)
{
    battleRetry.snapshotTaken = 0;
    battleRetry.snapshotRequested = smtGetRetryBattle() == RETRY_BATTLE_ON;
}

/* BtStartEncount's encounter tasks (the field's battle mode) and evtCmdBattle's battle start. */
tskTask_t *btStartMapEncount(void)
{
    requestBattleSnapshot();
    return BtCreateMapEncount();
}

tskTask_t *btStartDungeonEncount(void)
{
    requestBattleSnapshot();
    return BtCreateDungeonEncount();
}

/* The four name entries start with the Steven Report guide's names, in slot order: hero, heroine, Law Hero, Chaos Hero.
   The Japanese entry stores font indexes as u16; the English patch stores ASCII bytes in the same buffer. */
#define NAME_SLOT_COUNT 4
#define NAME_MAX_LENGTH 8
static const char defaultNamesEn[NAME_SLOT_COUNT][NAME_MAX_LENGTH + 1] = {"Kazuya", "Yuka", "Yuji", "Takeshi"};
static const u16 defaultNamesJp[NAME_SLOT_COUNT][NAME_MAX_LENGTH + 1] = {
    {88, 137, 118, 0}, {119, 88, 0}, {119, 85, 136, 0}, {98, 91, 94, 0}};

/* code_t_2cname's name entry start: the entry's buffer, empty as the game starts it, takes the slot's name with the
   cursor after it. */
tskTask_t *namCreateDefault(s32 humanId, u32 prio)
{
    tskTask_t *task = namCreate(humanId, prio);
    namWork_t *work = task != NULL ? task->work : NULL;
    s32 length = 0;
    if (work == NULL || !smtGetDefaultNames() || humanId < 0 || humanId >= NAME_SLOT_COUNT)
        return task;
    if (smtEnglishText) {
        const char *name = defaultNamesEn[humanId];
        u8 *bytes = (u8 *)work->name;
        for (; name[length] != 0; length++)
            bytes[length] = (u8)name[length];
        bytes[length] = 0;
    } else {
        const u16 *name = defaultNamesJp[humanId];
        for (; name[length] != 0; length++)
            work->name[length] = name[length];
        work->name[length] = 0;
    }
    work->nameLen = (s16)length;
    work->namePos = (s16)length;
    return task;
}

tskTask_t *btStartEventBattle(s16 kind, u32 enemyPic0, u32 enemyPic1)
{
    requestBattleSnapshot();
    return BtStart(kind, enemyPic0, enemyPic1);
}

/* scnUpdateModeBattle's and evtCmdBattle's game over after a lost battle. Both callers stop at a nonzero result (the
   game over runs) and go on at 0, so the window answers 1 and leaves them waiting. */
s32 btStartGameOver(void)
{
    if (!battleRetry.snapshotTaken || DAEventBitChk(EVENT_BIT_NO_GAME_OVER))
        return bootStartGameOver();
    if (!battleRetry.prompt) {
        battleRetry.items[0] = smtEnglishText ? A2C_ADDR(retryTextEn) : A2C_ADDR(retryText);
        battleRetry.items[1] = smtEnglishText ? A2C_ADDR(giveUpTextEn) : A2C_ADDR(giveUpText);
        tskTask_t *task = winMenuOpen(WIN_MENU_KIND_SMALL, RETRY_WINDOW_X, RETRY_WINDOW_Y, RETRY_WINDOW_W, 2, 0,
            A2C_ADDR(battleRetry.items), 2, WIN_MENU_OT, WIN_MENU_PRIO, 2, -1, 1);
        if (!task)
            return bootStartGameOver();
        u32 work = TASK_WORK(A2C_ADDR(task));
        A2C_MEM(s16, work, WIN_MENU_USE_ASCII) = 1;
        A2C_MEM(u16, work, WIN_MENU_NO_CANCEL) = 1;
        A2C_MEM(s16, work, WIN_MENU_CURSOR_VISIBLE) = 0;
        battleRetry.prompt = A2C_ADDR(task);
    }
    return 1;
}

/* The Retry / Give up window's work while it is open, else 0 (the driver answers it). */
u32 btGetRetryPrompt(void)
{
    return battleRetry.prompt ? TASK_WORK(battleRetry.prompt) : 0;
}

/* GameLoop's frame start: takes a requested snapshot, and acts on the window's answer. */
static void updateBattleRetry(void)
{
    if (battleRetry.snapshotRequested) {
        smtTakeBattleSnapshot();
        battleRetry.snapshotRequested = 0;
        battleRetry.snapshotTaken = 1;
    }
    if (!battleRetry.prompt)
        return;
    u32 work = btGetRetryPrompt();
    if (!A2C_MEM(u16, work, WIN_MENU_FINISHED))
        return;
    s16 choice = A2C_MEM(s16, work, WIN_MENU_CURSOR);
    tskKill((tskTask_t *)A2C_PTR(battleRetry.prompt));
    battleRetry.prompt = 0;
    if (choice == RETRY_CHOICE_RETRY) {
        smtRestoreBattleSnapshot();
        return;
    }
    battleRetry.snapshotTaken = 0;
    bootStartGameOver();
}

/* Save states (docs/settings.md): a hotkey's request is taken at GameLoop's frame start. After a load the port's own
   game state outside the game blocks starts over, as after a boot into that place. */
u32 smtUpdateSaveState(void);

static void updateSaveState(void)
{
    if (!smtUpdateSaveState())
        return;
    battleRetry.snapshotRequested = 0;
    battleRetry.snapshotTaken = 0;
    battleRetry.prompt = 0;
    battleAnimPlayer = 0;
    textSkipHeldFrames = 0;
}

/* Autosave (docs/settings.md): after a room or map change, once the field is idle, the suspend record (what QUIT
   writes: savStoreLocation kind 2, savCardBuildData) goes to saves/autosave.auto. The title's LOAD GAME list shows it as a
   fourth row, AUTO, in card work files[3] (free in load mode); the load starts at the record's resume location, as
   CONTINUE does. The card's suspend file and CONTINUE are unchanged. */
u32 smtCanAutosave(void);
void smtWriteAutosave(const u8 *record, u32 size);
u32 smtReadAutosave(u8 *record, u32 size);
u32 smtIsAutosaveWriting(void);
extern u8 bootTask[];
extern u8 scnTask[];
extern u8 evtWork[];
extern u8 pty_ptr[];

#define AUTOSAVE_NONE 0
#define AUTOSAVE_READY 1
#define AUTOSAVE_DAMAGED 2
#define AUTO_ROW 3               /* card work files[3]: the AUTO row */
#define SAV_FILE_ROWS 3          /* the card's save files, rows 0-2 */
#define SAV_FILE_EMPTY 0
#define SAV_FILE_USED 1
#define SAV_FILE_DAMAGED 2
#define SAV_KIND_SUSPEND 2       /* savCardWork_t.kind: the suspend record, resume location in pty */
#define SAV_AREA_AUTO 0xFFFF     /* savFileInfo_t.area while the AUTO row is drawn: no text has this id */
#define SAV_CARD_READ 5          /* savCardWork_t.mode: a read has ended */
#define SAV_CARD_ERROR 6
#define SAV_MSG_DAMAGED 0x1A     /* savSetMsg: the file is damaged */
#define SAV_STEP_SELECT 2        /* load steps: savLoadSelectFile, savLoadConfirm, savLoadRead */
#define SAV_STEP_CONFIRM 3
#define SAV_STEP_READ 4
#define SAV_MODE_LOAD 3          /* savWork_t.mode */
#define RESUME_LOCATION 0x12F0   /* pty: DAResumeLocSet's location */
#define RESUME_LOCATION_SIZE 0x24
#define TASK_ACTIVE 0x2C         /* u16 tskTask_t.active, 1 while the task runs */
#define BOOT_STATE 9             /* u8 boot task work */
#define BOOT_TITLE 2
#define BOOT_GAME 3
#define SCENE_PENDING 0          /* scnState bytes */
#define SCENE_CURRENT 1
#define SCENE_MAP2D 0
#define SCENE_DUNGEON 1
#define SCENE_WORK_MODE 16       /* u8 scene task work: the field mode, 0xFF while the field runs */
#define SCENE_WORK_LOADED 18     /* u8 nonzero once the scene has loaded */
#define FIELD_MODE_NONE 0xFF
#define LOCATION_MAP 0x14        /* s32 scnLocation_t map */
#define EVENT_STATE 132          /* u32 evtWork_t: 0x80 idle */
#define EVENT_IDLE 0x80
#define DNG_MOVE_STATE 0x5BA6    /* s16 0, or a door or darkness step in progress */
#define M2D_TASK 0x0000
#define TITLE_CURSOR 0x8DC       /* s16 ttlScreenWork_t: the menu row, 1 LOAD GAME, 2 CONTINUE */
#define TITLE_SAV_TASK 0x8E0     /* tskTask_t * the save screen */
#define TITLE_RESULT 0x3F1C      /* u16 0 starts at scnGetSaveLocation, 1 at DAResumeLocGet */
#define TITLE_LOAD 1
#define TITLE_CONTINUE 2
#define TITLE_RESULT_SAVE 0
#define TITLE_RESULT_RESUME 1
/* scnUpdateMap2D and scnUpdateDungeon open no system menu on START (so no QUIT) while this event bit is set. */
#define EVENT_BIT_NO_SYSTEM_MENU 0xE5
/* Dungeon tile areas (dngGetTile) whose name is "suspend save not allowed" (中断セーブ不可, text 7: area + 0x59), the
   name CONTINUE shows for a suspend made there. */
#define AREA_NO_SUSPEND_FIRST 100
#define AREA_NO_SUSPEND_LAST 111
/* The indicator: "AUTOSAVE" at the bottom right in ASCII mode 2 (8x10) while the file is written and 1 s after; without
   an overscan crop it sits in the field's frame. */
#define AUTOSAVE_SHOWN_FRAMES 30
#define AUTOSAVE_TEXT_W 64     /* 8 characters */
#define OVERLAY_TEXT_H 10
#define OVERLAY_MARGIN 8        /* from the shown picture's edge (display.overscan_crop) */
#define OVERLAY_MARGIN_Y 2
#define SCREEN_W 320
#define SCREEN_H 240
#define ASCII_MODE_SMALL 2      /* fontDrawAscii mode: 8x10, color in bits 8-11 */
#define ASCII_COLOR_GREY 1
#define OVERLAY_TEXT_MODE ((ASCII_COLOR_GREY << 8) | ASCII_MODE_SMALL)
#define OVERLAY_OT 1            /* in front of the field's frame */

static struct {
    s32 scene, map;       /* the field seen last; -1 outside the game */
    a2c_bool pending;     /* a room or map change waits for the idle field */
    u32 list;             /* the savWork_t whose list has the AUTO row, 0 when none */
    a2c_bool wrap;        /* savUpdateCursor runs for that list */
    a2c_bool shifted;     /* savDrawFiles draws rows 1-3 */
    a2c_bool loaded;      /* the AUTO row was read */
    u16 *areaText;        /* the AUTO row's area name while it is drawn */
    u32 shownFrames;      /* frames the indicator still shows */
} autosave = {-1, -1, 0, 0, 0, 0, 0, 0, 0};

static const char autosaveText[] = "AUTOSAVE";

/* The title screen's version text: "V" and smtVersion upper cased, bottom left below the copyright line, in a 5x7
   pixel font drawn as flat rectangles (a scaled game font would blur). */
#define VERSION_TEXT_SIZE 40
#define VERSION_GLYPH_W 5
#define VERSION_GLYPH_H 7
#define VERSION_ADVANCE 6
#define VERSION_MARGIN_Y 3
#define UI_ORIGIN_X 0xA0 /* the UI list's draw offset: gfxAddSprite16 subtracts it */
#define UI_ORIGIN_Y 0x46
#define VERSION_GREY 0x58
static char versionText[VERSION_TEXT_SIZE];
static void *allocPrim(u32 size);
extern u8 gfxUiOt[];

static const struct {
    char ch;
    u8 rows[VERSION_GLYPH_H]; /* bit 4 is the left column */
} versionGlyphs[] = {
    {'0', {0x0E, 0x11, 0x13, 0x15, 0x19, 0x11, 0x0E}}, {'1', {0x04, 0x0C, 0x04, 0x04, 0x04, 0x04, 0x0E}},
    {'2', {0x0E, 0x11, 0x01, 0x02, 0x04, 0x08, 0x1F}}, {'3', {0x1E, 0x01, 0x01, 0x0E, 0x01, 0x01, 0x1E}},
    {'4', {0x02, 0x06, 0x0A, 0x12, 0x1F, 0x02, 0x02}}, {'5', {0x1F, 0x10, 0x1E, 0x01, 0x01, 0x11, 0x0E}},
    {'6', {0x0E, 0x10, 0x10, 0x1E, 0x11, 0x11, 0x0E}}, {'7', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x08, 0x08}},
    {'8', {0x0E, 0x11, 0x11, 0x0E, 0x11, 0x11, 0x0E}}, {'9', {0x0E, 0x11, 0x11, 0x0F, 0x01, 0x01, 0x0E}},
    {'A', {0x0E, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}}, {'B', {0x1E, 0x11, 0x11, 0x1E, 0x11, 0x11, 0x1E}},
    {'C', {0x0E, 0x11, 0x10, 0x10, 0x10, 0x11, 0x0E}}, {'D', {0x1E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x1E}},
    {'E', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x1F}}, {'F', {0x1F, 0x10, 0x10, 0x1E, 0x10, 0x10, 0x10}},
    {'G', {0x0E, 0x11, 0x10, 0x17, 0x11, 0x11, 0x0F}}, {'H', {0x11, 0x11, 0x11, 0x1F, 0x11, 0x11, 0x11}},
    {'I', {0x0E, 0x04, 0x04, 0x04, 0x04, 0x04, 0x0E}}, {'J', {0x07, 0x02, 0x02, 0x02, 0x02, 0x12, 0x0C}},
    {'K', {0x11, 0x12, 0x14, 0x18, 0x14, 0x12, 0x11}}, {'L', {0x10, 0x10, 0x10, 0x10, 0x10, 0x10, 0x1F}},
    {'M', {0x11, 0x1B, 0x15, 0x15, 0x11, 0x11, 0x11}}, {'N', {0x11, 0x19, 0x15, 0x13, 0x11, 0x11, 0x11}},
    {'O', {0x0E, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}}, {'P', {0x1E, 0x11, 0x11, 0x1E, 0x10, 0x10, 0x10}},
    {'Q', {0x0E, 0x11, 0x11, 0x11, 0x15, 0x12, 0x0D}}, {'R', {0x1E, 0x11, 0x11, 0x1E, 0x14, 0x12, 0x11}},
    {'S', {0x0F, 0x10, 0x10, 0x0E, 0x01, 0x01, 0x1E}}, {'T', {0x1F, 0x04, 0x04, 0x04, 0x04, 0x04, 0x04}},
    {'U', {0x11, 0x11, 0x11, 0x11, 0x11, 0x11, 0x0E}}, {'V', {0x11, 0x11, 0x11, 0x11, 0x11, 0x0A, 0x04}},
    {'W', {0x11, 0x11, 0x11, 0x15, 0x15, 0x15, 0x0A}}, {'X', {0x11, 0x11, 0x0A, 0x04, 0x0A, 0x11, 0x11}},
    {'Y', {0x11, 0x11, 0x0A, 0x04, 0x04, 0x04, 0x04}}, {'Z', {0x1F, 0x01, 0x02, 0x04, 0x08, 0x10, 0x1F}},
    {'.', {0, 0, 0, 0, 0, 0x06, 0x06}},                {'-', {0, 0, 0, 0x1F, 0, 0, 0}},
    {'+', {0, 0x04, 0x04, 0x1F, 0x04, 0x04, 0}},
};

static u8 getBootState(void)
{
    u32 task = A2C_MEM(u32, A2C_ADDR(bootTask), 0);
    return task && TASK_WORK(task) ? A2C_MEM(u8, TASK_WORK(task), BOOT_STATE) : 0;
}

/* The pad moves the player: no scene load, field mode, event, step, turn, bump or script move. */
static a2c_bool isFieldIdle(s32 scene)
{
    u32 task = A2C_MEM(u32, A2C_ADDR(scnTask), 0);
    u32 event = A2C_MEM(u32, A2C_ADDR(evtWork), 0);
    if (A2C_MEM(u8, A2C_ADDR(scnState), SCENE_PENDING) != 0 || !task || !TASK_WORK(task) ||
        A2C_MEM(u8, TASK_WORK(task), SCENE_WORK_LOADED) == 0 ||
        A2C_MEM(u8, TASK_WORK(task), SCENE_WORK_MODE) != FIELD_MODE_NONE)
        return 0;
    if (event && A2C_MEM(u32, event, EVENT_STATE) != EVENT_IDLE)
        return 0;
    if (scene == SCENE_DUNGEON) {
        u32 work = getDngWork();
        u32 field = work ? A2C_MEM(u32, work, DNG_TASK) : 0;
        return field && A2C_MEM(u32, field, TASK_FUNC) == A2C_ADDR(dngMainProc) &&
               getDngPos(DNG_POS_X) == getDngDest(DNG_POS_X) && getDngPos(DNG_POS_Z) == getDngDest(DNG_POS_Z) &&
               getDngPos(DNG_POS_DIR) == getDngDest(DNG_POS_DIR) && A2C_MEM(s16, work, DNG_MOVE_STATE) == 0 &&
               A2C_MEM(s16, work, DNG_SLIDE_KIND) == 0 && A2C_MEM(s16, work, DNG_BUSY) == 0;
    }
    u32 work = A2C_MEM(u32, A2C_ADDR(m2dWork), 0);
    u32 field = work ? A2C_MEM(u32, work, M2D_TASK) : 0;
    return field && A2C_MEM(u32, field, TASK_FUNC) == A2C_ADDR(FieldMapProc) &&
           A2C_MEM(s16, work, M2D_SCROLL_COUNT) == -1;
}

/* The game forbids its own suspend here: START opens no system menu, or the tile's area is named "suspend save not
   allowed". */
static a2c_bool isSuspendForbidden(s32 scene)
{
    if (DAEventBitChk(EVENT_BIT_NO_SYSTEM_MENU))
        return 1;
    s32 area = scene == SCENE_DUNGEON ? dngGetTile() : -1;
    return area >= AREA_NO_SUSPEND_FIRST && area <= AREA_NO_SUSPEND_LAST;
}

/* Builds the suspend record as QUIT does and writes it. savStoreLocation's resume location goes into the record only:
   the live party keeps its own. */
static void writeAutosave(void)
{
    savCardWork_t card = {0};
    savCardData_t record;
    u8 resume[RESUME_LOCATION_SIZE];
    u32 pty = A2C_MEM(u32, A2C_ADDR(pty_ptr), 0);
    for (u32 i = 0; i < RESUME_LOCATION_SIZE; i++)
        resume[i] = A2C_MEM(u8, pty, RESUME_LOCATION + i);
    card.data = &record;
    card.kind = SAV_KIND_SUSPEND;
    savStoreLocation(&card);
    s32 built = savCardBuildData(&card);
    for (u32 i = 0; i < RESUME_LOCATION_SIZE; i++)
        A2C_MEM(u8, pty, RESUME_LOCATION + i) = resume[i];
    if (built) {
        smtWriteAutosave((const u8 *)&record, sizeof record);
        autosave.shownFrames = AUTOSAVE_SHOWN_FRAMES;
    }
}

static void setAutosavePending(void)
{
    autosave.pending = 1;
}

/* GameLoop's frame start: a dungeon door step (dngFadeOutStep) or a change of scene or map is written once the
   field is idle and the game would allow a suspend there. */
static void updateAutosave(void)
{
    if (smtIsAutosaveWriting())
        autosave.shownFrames = AUTOSAVE_SHOWN_FRAMES;
    else if (autosave.shownFrames)
        autosave.shownFrames--;
    if (getBootState() != BOOT_GAME) {
        autosave.scene = autosave.map = -1;
        autosave.pending = 0;
        return;
    }
    s32 scene = A2C_MEM(u8, A2C_ADDR(scnState), SCENE_CURRENT);
    if ((scene != SCENE_MAP2D && scene != SCENE_DUNGEON) || !isFieldIdle(scene))
        return;
    s32 map = A2C_MEM(s32, A2C_ADDR(scnLocation), LOCATION_MAP);
    if (autosave.scene >= 0 && (scene != autosave.scene || map != autosave.map))
        autosave.pending = 1;
    autosave.scene = scene;
    autosave.map = map;
    if (!autosave.pending || !smtGetAutosave()) {
        autosave.pending = 0;
        return;
    }
    if (!smtCanAutosave() || isSuspendForbidden(scene))
        return;
    autosave.pending = 0;
    writeAutosave();
}

/* True while the autosave indicator shows. */
u32 smtIsAutosaveShown(void)
{
    return autosave.shownFrames != 0;
}

/* A run of lit pixels of one glyph row as a TILE. */
static void drawVersionRun(s16 x, s16 y, s16 w)
{
    TILE *tile = allocPrim(sizeof(TILE));
    SetTile(tile);
    tile->r0 = tile->g0 = tile->b0 = VERSION_GREY;
    tile->x0 = (s16)(x - UI_ORIGIN_X);
    tile->y0 = (s16)(y - UI_ORIGIN_Y);
    tile->w = w;
    tile->h = 1;
    AddPrim((u32 *)A2C_PTR(A2C_MEM(u32, A2C_ADDR(gfxUiOt), 0)) + OVERLAY_OT, tile);
}

static void drawVersionText(s16 x, s16 y)
{
    if (!versionText[0]) {
        u32 i = 0;
        versionText[i++] = 'V';
        for (const char *c = smtGetVersionText(); *c && i < VERSION_TEXT_SIZE - 1; c++)
            versionText[i++] = *c >= 'a' && *c <= 'z' ? (char)(*c - 'a' + 'A') : *c;
    }
    for (const char *c = versionText; *c; c++, x += VERSION_ADVANCE) {
        for (u32 g = 0; g < sizeof versionGlyphs / sizeof versionGlyphs[0]; g++) {
            if (versionGlyphs[g].ch != *c)
                continue;
            for (u32 row = 0; row < VERSION_GLYPH_H; row++) {
                u32 bits = versionGlyphs[g].rows[row];
                for (s32 col = 0; col < VERSION_GLYPH_W; col++) {
                    if (!(bits >> (VERSION_GLYPH_W - 1 - col) & 1))
                        continue;
                    s32 end = col;
                    while (end + 1 < VERSION_GLYPH_W && (bits >> (VERSION_GLYPH_W - 2 - end) & 1))
                        end++;
                    drawVersionRun((s16)(x + col), (s16)(y + (s16)row), (s16)(end - col + 1));
                    col = end;
                }
            }
            break;
        }
    }
}

/* After the frame's tasks: the autosave indicator in the game, the version on the title. */
static void drawOverlays(void)
{
    s16 insetX = (s16)smtGetShownInset(SHOWN_AXIS_X);
    s16 bottom = (s16)(SCREEN_H - smtGetShownInset(SHOWN_AXIS_Y) - OVERLAY_MARGIN_Y - OVERLAY_TEXT_H);
    if (autosave.shownFrames)
        fontDrawAscii((u16 *)autosaveText, SCREEN_W - insetX - OVERLAY_MARGIN - AUTOSAVE_TEXT_W, bottom,
            OVERLAY_TEXT_MODE, OVERLAY_OT);
    if (getBootState() != BOOT_TITLE)
        return;
    drawVersionText(insetX + OVERLAY_MARGIN,
        SCREEN_H - smtGetShownInset(SHOWN_AXIS_Y) - VERSION_MARGIN_Y - VERSION_GLYPH_H);
}

static savCardWork_t *getCardWork(savWork_t *work)
{
    u32 task = A2C_ADDR(work->cardTask);
    return task && A2C_MEM(u16, task, TASK_ACTIVE) == 1 ? (savCardWork_t *)A2C_PTR(TASK_WORK(task)) : 0;
}

static a2c_bool hasAutoRow(savWork_t *work)
{
    return autosave.list != 0 && autosave.list == A2C_ADDR(work) && work->mode == SAV_MODE_LOAD;
}

static a2c_bool isAutoSelected(savCardWork_t *card)
{
    return autosave.list != 0 && getCardWork((savWork_t *)A2C_PTR(autosave.list)) == card && card->cur == AUTO_ROW;
}

/* The title's LOAD GAME list only: the in-game load restarts at the save location. */
static a2c_bool canListAutosave(void)
{
    savCardData_t record;
    return getBootState() == BOOT_TITLE && smtReadAutosave((u8 *)&record, sizeof record) != AUTOSAVE_NONE;
}

/* savLoadOpenCard's file test: an autosave counts as a file. */
s16 savLoadAnyFile(savCardWork_t *card)
{
    autosave.list = 0;
    autosave.loaded = 0;
    return savCardAnyFile(card) || canListAutosave();
}

/* savLoadOpenCard's card test: with an autosave a card without a save file (unformatted, none) still lists it. */
s32 savLoadIsCardReady(savCardWork_t *card, s16 mode)
{
    if (savIsMode(card, mode))
        return 1;
    if (!savIsMode(card, SAV_CARD_ERROR) || !canListAutosave())
        return 0;
    for (s32 i = 0; i < SAV_FILE_ROWS; i++)
        card->files[i].status = SAV_FILE_EMPTY;
    card->fileCount = 0;
    return 1;
}

/* savLoadReadFiles' end: the AUTO row from the autosave's file info, or damaged. A card without a save file starts
   on it. */
s32 savLoadEndReadFiles(savWork_t *work, s16 next)
{
    savCardWork_t *card = getCardWork(work);
    if (next == SAV_STEP_SELECT && card && getBootState() == BOOT_TITLE) {
        savCardData_t record;
        u32 state = smtReadAutosave((u8 *)&record, sizeof record);
        savFileInfo_t *row = &card->files[AUTO_ROW];
        if (state == AUTOSAVE_READY) {
            *row = record.info;
            row->status = SAV_FILE_USED;
        } else {
            *row = (savFileInfo_t){0};
            row->status = SAV_FILE_DAMAGED;
        }
        if (state != AUTOSAVE_NONE) {
            autosave.list = A2C_ADDR(work);
            a2c_bool anyFile = 0;
            for (s32 i = 0; i < SAV_FILE_ROWS; i++)
                anyFile |= card->files[i].status != SAV_FILE_EMPTY;
            if (!anyFile)
                card->cur = AUTO_ROW;
        }
    }
    return savEndStep(work, next);
}

/* savCheckButtons' cursor step, and savUpdateCursor's wrap: with the AUTO row the cursor wraps over four rows. */
s32 savUpdateListCursor(savWork_t *work)
{
    autosave.wrap = hasAutoRow(work);
    s32 result = savUpdateCursor(work);
    autosave.wrap = 0;
    return result;
}

s16 savWrapCursor(s16 count, s16 index)
{
    return wrapIndex(autosave.wrap ? (s16)(count + 1) : count, index);
}

/* savTask's list: with AUTO selected the three boxes show rows 1-3 (FILE2, FILE3, AUTO). */
void savDrawList(savWork_t *work)
{
    savCardWork_t *card = getCardWork(work);
    if (!card || !hasAutoRow(work) || card->cur != AUTO_ROW) {
        savDrawFiles(work);
        return;
    }
    savFileInfo_t first = card->files[0];
    autosave.areaText = savGetFileLocText(A2C_ADDR(card), AUTO_ROW);
    for (s32 i = 0; i < SAV_FILE_ROWS; i++)
        card->files[i] = card->files[i + 1];
    u16 area = card->files[AUTO_ROW - 1].area;
    card->files[AUTO_ROW - 1].area = SAV_AREA_AUTO;
    card->cur = AUTO_ROW - 1;
    autosave.shifted = 1;
    savDrawFiles(work);
    autosave.shifted = 0;
    card->files[AUTO_ROW - 1].area = area;
    card->cur = AUTO_ROW;
    for (s32 i = SAV_FILE_ROWS; i > 0; i--)
        card->files[i] = card->files[i - 1];
    card->files[0] = first;
}

/* savDrawFiles' area name: the AUTO row holds a suspend record, whose area is a scene area id (scnGetAreaId), so
   it gets the name CONTINUE shows (savGetFileLocText) instead of a card file's text id. */
u16 *savGetAreaText(s32 area)
{
    if (autosave.shifted && area == SAV_AREA_AUTO)
        return autosave.areaText;
    return msgGetText1Ext(area);
}

/* savDrawFiles' row label ("%s%u", "FILE", row + 1): the shifted rows count from FILE2, the last is AUTO. */
s32 savFormatFileLabel(s32 dst, const char *format, ...)
{
    SMT_VA_LIST args;
    SMT_VA_START(args, format);
    u32 name = SMT_VA_ARG(args, u32);
    u32 number = SMT_VA_ARG(args, u32);
    SMT_VA_END(args);
    if (!autosave.shifted)
        return sprintf(dst, format, name, number);
    if (number == SAV_FILE_ROWS)
        return sprintf(dst, "%s", "AUTO");
    return sprintf(dst, format, name, number + 1);
}

/* savLoadSelectFile's next step: AUTO loads without the confirm prompt, whose text names file N. */
s32 savLoadEndSelect(savWork_t *work, s16 next)
{
    savCardWork_t *card = getCardWork(work);
    if (next == SAV_STEP_CONFIRM && card && isAutoSelected(card))
        next = SAV_STEP_READ;
    return savEndStep(work, next);
}

/* savLoadRead's read: AUTO reads the autosave into the card's data, which savCardApplyData applies; a file damaged
   since the list was made shows the damaged message and returns to the list. */
s32 savLoadStartRead(savCardWork_t *card)
{
    if (!isAutoSelected(card))
        return savCardStartRead(card);
    if (smtReadAutosave((u8 *)card->data, sizeof(savCardData_t)) == AUTOSAVE_READY) {
        autosave.loaded = 1;
        savSetMode(card, SAV_CARD_READ);
    } else {
        card->msgId = SAV_MSG_DAMAGED;
        savSetMode(card, SAV_CARD_ERROR);
    }
    return 1;
}

/* The title's wait for the save screen: LOAD GAME of the AUTO row starts at the resume location, as CONTINUE does. */
void ttlScreenLoadWait(tskTask_t *task)
{
    u32 work = TASK_WORK(A2C_ADDR(task));
    u32 sav = A2C_MEM(u32, work, TITLE_SAV_TASK);
    if (!sav || A2C_MEM(u16, sav, TASK_ACTIVE) != 1 || !savIsDone((savWork_t *)A2C_PTR(TASK_WORK(sav))))
        return;
    if (savIsLoaded((savWork_t *)A2C_PTR(TASK_WORK(sav)))) {
        s16 cursor = A2C_MEM(s16, work, TITLE_CURSOR);
        if (cursor == TITLE_LOAD)
            A2C_MEM(u16, work, TITLE_RESULT) = autosave.loaded ? TITLE_RESULT_RESUME : TITLE_RESULT_SAVE;
        else if (cursor == TITLE_CONTINUE)
            A2C_MEM(u16, work, TITLE_RESULT) = TITLE_RESULT_RESUME;
        return;
    }
    savRestartBgm((s32)TASK_WORK(sav));
    tskKill((tskTask_t *)A2C_PTR(sav));
    A2C_MEM(u32, work, TITLE_SAV_TASK) = 0;
    hudSetViewFrameMode(3);
    A2C_MEM(u32, A2C_ADDR(task), 0) = A2C_ADDR(ttlScreenLoadCancel);
}

/* --load-autosave: the title goes to its menu as START does during the attract text, and the menu ends as LOAD GAME of
   the AUTO row does, without the save screen. Without a sound autosave the title stays. */
u32 smtIsAutosaveBootPending(void);
void smtEndAutosaveBoot(u32 state);

#define BOOT_TITLE_TASK 4        /* u32 boot task work: the title task (ttlUpdateTask) */
#define TITLE_TASK_MENU 4        /* u32 ttlUpdateTask work: the menu task, whose work word 0 is the ttlScreen task */
#define TITLE_TASK_STATE 79      /* u8 ttlUpdateTask work */
#define TITLE_ATTRACT_FIRST 4    /* states 4-0x34 run the attract text; START jumps to TITLE_SKIP */
#define TITLE_ATTRACT_LAST 0x34
#define TITLE_SKIP 0x35
#define TITLE_MENU 0x3E          /* waits for the menu result */
#define TITLE_NO_RESULT (-1)

static void updateAutosaveBoot(void)
{
    if (!smtIsAutosaveBootPending() || getBootState() != BOOT_TITLE)
        return;
    u32 title = A2C_MEM(u32, TASK_WORK(A2C_MEM(u32, A2C_ADDR(bootTask), 0)), BOOT_TITLE_TASK);
    if (!title || A2C_MEM(u32, title, TASK_FUNC) != A2C_ADDR(ttlUpdateTask))
        return;
    u32 work = TASK_WORK(title);
    u8 state = A2C_MEM(u8, work, TITLE_TASK_STATE);
    if (state >= TITLE_ATTRACT_FIRST && state <= TITLE_ATTRACT_LAST) {
        A2C_MEM(u8, work, TITLE_TASK_STATE) = TITLE_SKIP;
        return;
    }
    u32 menu = state == TITLE_MENU ? A2C_MEM(u32, work, TITLE_TASK_MENU) : 0;
    u32 screen = menu ? A2C_MEM(u32, TASK_WORK(menu), 0) : 0;
    if (!screen || A2C_MEM(u16, screen, TASK_ACTIVE) != 1 ||
        A2C_MEM(s16, TASK_WORK(screen), TITLE_RESULT) != TITLE_NO_RESULT)
        return;
    savCardData_t record;
    u32 loaded = smtReadAutosave((u8 *)&record, sizeof record);
    smtEndAutosaveBoot(loaded);
    if (loaded != AUTOSAVE_READY)
        return;
    savCardWork_t card = {0};
    card.data = &record;
    savCardApplyData(&card);
    A2C_MEM(s16, TASK_WORK(screen), TITLE_RESULT) = TITLE_RESULT_RESUME;
}

/* The title menu with two more rows, CONFIG (the port's option pages) and QUIT GAME (the quit prompt). The rows move up
   to fit between the logo and the copyright line. Texts 4 and 5 are NEW GAME's NORMAL and EXPERT; the menu shows CONFIG
   and QUIT GAME in them, built again at the start of the first frame after the menu and the submenu switch: a text
   drawn in the frame still has its sprites in the OT. */
extern u8 ttlMenuTexts[];
extern u8 ttlMenuEnabledInit[];
tskTask_t *cfgOpenPortPages(u32 prio);
void smtRequestClose(void);

#define TITLE_ROWS 5
#define TITLE_ROW_Y 98
#define TITLE_ROW_H 24
#define TITLE_ROW_NEW_GAME 0
#define TITLE_ROW_CONFIG 3
#define TITLE_ROW_QUIT 4
#define TITLE_TEXT_CONFIG 4
#define TITLE_TEXT_QUIT 5
#define TITLE_TEXT_NEW_GAME 1
#define TITLE_MENU_TEXT_SIZE 48  /* ttlMenuTexts entry: s16 x, y, letters[16], count, then 5 s16 ttlTextInit params */
#define TITLE_MENU_TEXT_LETTERS 4
#define TITLE_MENU_TEXT_COUNT 36
#define TITLE_MENU_TEXT_PARAMS 38
#define TITLE_LETTER_W 10
#define TITLE_LETTER_SPACE 3     /* NEW GAME's fourth letter */
#define TITLE_SPACE (-1)
#define TITLE_BAR_X 0x6B
#define TITLE_BAR_W 0x6A
#define TITLE_BAR_H 0x20
#define TITLE_SUBMENU_ROWS 2
#define TITLE_SUBMENU_Y 0x92
#define TITLE_LAYER_FRONT 3
#define TITLE_CLUT_X 0
#define TITLE_CLUT_Y 0x1F6
#define TITLE_CLUT_DIM 0x30
#define TITLE_SOUND_CONFIRM 2
#define TITLE_SOUND_CANCEL 3
#define TITLE_SOUND_NO_SAVE 5
#define TITLE_RESULT_NEW_GAME 2
#define TITLE_RESULT_EXPERT 3
#define TITLE_SAVE_LIST 0x900000
#define TITLE_SAVE_LIST_ROW 2276 /* u16 savWork_t: the list row */
#define CFG_PRIO 0xC00000
#define PAD_BIT_COUNT 16

/* The letters F J K Q V Z in the title font's blank cells 27-32 (VRAM 576,30, 4 bpp, 10x10 each): CLUT indices, 2
   white, 3-14 the grey edge ramp, '.' transparent (15). Drawn from the strokes of E, U, H and X, O, Y and X, E and X. */
#define TITLE_LETTER_F 27
#define TITLE_LETTER_Q 30
#define TITLE_NEW_LETTERS 6
#define TITLE_FONT_X 576
#define TITLE_FONT_ROW_Y 30
static const char titleLetters[TITLE_LETTER_W][TITLE_NEW_LETTERS * TITLE_LETTER_W + 1] = {
    ".........." ".........." ".........." ".........." ".........." "..........",
    "222222229." "......d78." "44e...b29." ".d22222d.." "94e...e49." "222222222.",
    "22ceeeeee." "......d24." "22e..b29.." "d24..e42e." "736...637." "eeeee729e.",
    "22d......." "......d24." "22e.b29..." "82....e28." "c29...92c." ".....92b..",
    "22ceeeee.." "......d24." "22eb29...." "33.....34." ".a2e.e2a.." "....92b...",
    "22222222d." "......d24." "22229....." "24.....42." ".d29.92d.." "...92b....",
    "22d......." "......d24." "22e92b...." "33.....34." "..72e27..." "..92b.....",
    "22d......." "22b...b24." "22e.92b..." "82e.c2e28." "..b2a2b..." ".92b......",
    "22d......." "726...627." "22e..92b.." "d24e.b42d." "...525...." "92beeeeee.",
    "22d......." ".a22222a.." "44e...72d." ".e42223b2e" "...b2b...." "222222222e",
};
static u16 titleLetterImage[TITLE_LETTER_W][TITLE_NEW_LETTERS * TITLE_LETTER_W / 4];

static const s16 titleConfigLetters[] = {2, 11, 10, TITLE_LETTER_F, 7, 5};
static const s16 titleQuitLetters[] = {TITLE_LETTER_Q, 16, 7, 15, TITLE_SPACE, 5, 0, 9, 4};

_Static_assert(SMT_OFFSETOF(savWork_t, cardTask) == 2232, "savWork_t layout");

static struct {
    tskTask_t *config;        /* the CONFIG screen's task while it shows */
    a2c_bool submenuTexts;    /* texts 4 and 5 hold NORMAL and EXPERT */
} title;

static void uploadTitleLetters(void)
{
    for (u32 y = 0; y < TITLE_LETTER_W; y++)
        for (u32 x = 0; x < TITLE_NEW_LETTERS * TITLE_LETTER_W; x++) {
            char c = titleLetters[y][x];
            u16 index = c == '.' ? 15 : c <= '9' ? c - '0' : c - 'a' + 10;
            titleLetterImage[y][x / 4] |= (u16)(index << (4 * (x % 4)));
        }
    RECT rect = {TITLE_FONT_X, TITLE_FONT_ROW_Y, TITLE_NEW_LETTERS * TITLE_LETTER_W / 4, TITLE_LETTER_W};
    LoadImage(&rect, (u32 *)titleLetterImage);
}

static u8 *getMenuText(u32 entry)
{
    return ttlMenuTexts + TITLE_MENU_TEXT_SIZE * entry;
}

/* Builds text `text` as ttlScreenInitTexts does from ttlMenuTexts entry `entry`, at y; with `letters`, those letters
   centred like the entry's. */
static void initTitleText(ttlScreenWork_t *work, u32 text, u32 entry, s16 y, const s16 *letters, s16 count)
{
    u8 *menu = getMenuText(entry);
    s16 *menuLetters = (s16 *)(menu + TITLE_MENU_TEXT_LETTERS);
    s16 *params = (s16 *)(menu + TITLE_MENU_TEXT_PARAMS);
    s16 menuCount = *(s16 *)(menu + TITLE_MENU_TEXT_COUNT);
    s16 x = *(s16 *)menu;
    static s16 letterBuffer[16];
    if (letters) {
        s16 space = ((s16 *)(getMenuText(TITLE_TEXT_NEW_GAME) + TITLE_MENU_TEXT_LETTERS))[TITLE_LETTER_SPACE];
        for (s16 i = 0; i < count; i++)
            letterBuffer[i] = letters[i] == TITLE_SPACE ? space : letters[i];
        x += (s16)(TITLE_LETTER_W * (menuCount - count) / 2);
        menuLetters = letterBuffer;
        menuCount = count;
    }
    ttlTextInit(&work->texts[text], x, y, menuLetters, menuCount, params[0], params[1], params[2], params[3], params[4]);
}

static void initTitleMenuTexts(ttlScreenWork_t *work)
{
    for (u32 text = TITLE_TEXT_NEW_GAME; text < TITLE_TEXT_NEW_GAME + TITLE_ROW_CONFIG; text++)
        initTitleText(work, text, text, (s16)(TITLE_ROW_Y + TITLE_ROW_H * (text - TITLE_TEXT_NEW_GAME)), NULL, 0);
}

/* Texts 4 and 5 as the menu's CONFIG and QUIT GAME rows, or as the new game submenu's NORMAL and EXPERT. */
static void initTitleExtraTexts(ttlScreenWork_t *work, a2c_bool submenu)
{
    if (title.submenuTexts == submenu)
        return;
    title.submenuTexts = submenu;
    if (submenu) {
        for (u32 text = TITLE_TEXT_CONFIG; text <= TITLE_TEXT_QUIT; text++)
            initTitleText(work, text, text, *(s16 *)(getMenuText(text) + 2), NULL, 0);
        return;
    }
    initTitleText(work, TITLE_TEXT_CONFIG, TITLE_TEXT_NEW_GAME, TITLE_ROW_Y + TITLE_ROW_H * TITLE_ROW_CONFIG,
        titleConfigLetters, (s16)(sizeof titleConfigLetters / sizeof titleConfigLetters[0]));
    initTitleText(work, TITLE_TEXT_QUIT, TITLE_TEXT_NEW_GAME, TITLE_ROW_Y + TITLE_ROW_H * TITLE_ROW_QUIT,
        titleQuitLetters, (s16)(sizeof titleQuitLetters / sizeof titleQuitLetters[0]));
}

s32 ttlScreenInitTexts(ttlScreenWork_t *work)
{
    uploadTitleLetters();
    initTitleText(work, 0, 0, *(s16 *)(getMenuText(0) + 2), NULL, 0);
    initTitleMenuTexts(work);
    title.submenuTexts = 1;
    initTitleExtraTexts(work, 0);
    return 0;
}

/* ttlScreenDrawTexts for the five rows: each row's letters in white, or dim when disabled; a row is drawn once the
   one above has shown in full. True when all have. */
static a2c_bool drawTitleMenuTexts(ttlScreenWork_t *work, const s32 *enabled)
{
    static const u16 rows[TITLE_ROWS] = {1, 2, 3, TITLE_TEXT_CONFIG, TITLE_TEXT_QUIT};
    for (u32 row = 0; row < TITLE_ROWS; row++) {
        ttlText_t *text = &work->texts[rows[row]];
        u16 clut = GetClut(enabled[row] ? TITLE_CLUT_X : TITLE_CLUT_DIM, TITLE_CLUT_Y);
        for (s16 i = 0; i < text->count; i++) {
            text->letters[i].params.clut = clut;
            gfxSetupSpriteTask(&text->letters[i].sprite, &text->letters[i].params);
        }
        if (!ttlTextDrawReveal(text))
            return 0;
    }
    return 1;
}

static void drawTitleBackground(ttlScreenWork_t *work)
{
    ttlScreenDrawBgLayers(work);
    ttlLayerDraw(&work->layers[0]);
    ttlLayerDraw(&work->layers[TITLE_LAYER_FRONT]);
}

static tskTask_t *getTaskIfActive(tskTask_t *task)
{
    return task && task->active == 1 ? task : NULL;
}

static void setTaskFunc(tskTask_t *task, void (*func)(tskTask_t *))
{
    A2C_MEM(u32, A2C_ADDR(task), 0) = A2C_ADDR(func);
}

/* PRESS ANY BUTTON: any button starts the save list check and shows the menu. */
void ttlScreenPressStart(tskTask_t *task)
{
    ttlScreenWork_t *work = (ttlScreenWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(task)));
    drawTitleBackground(work);
    ttlScreenDrawBlinkText(work);
    a2c_bool pressed = 0;
    for (s32 bit = 0; bit < PAD_BIT_COUNT && !pressed; bit++)
        pressed = padTestTrigger(0, bit) != 0;
    if (!pressed)
        return;
    sndPlaySeq(TITLE_SOUND_CONFIRM);
    work->saveTask = savCreate(0, 0, TITLE_SAVE_LIST);
    if (!getTaskIfActive(work->cursorBarTask)) {
        work->cursorBarTask = winCursorBarCreate(TITLE_BAR_X, TITLE_ROW_Y, TITLE_BAR_W, TITLE_BAR_H, work->prio + 1);
        work->cursorBarTask->visible = 0;
    }
    setTaskFunc(task, ttlScreenShowMenu);
}

/* Waits for the save list check, then the menu; returning from LOAD GAME, the cursor goes back to its row. */
void ttlScreenShowMenu(tskTask_t *task)
{
    ttlScreenWork_t *work = (ttlScreenWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(task)));
    drawTitleBackground(work);
    if (!ttlScreenSaveBusy(work))
        return;
    u16 cursor = 0;
    tskTask_t *save = getTaskIfActive(work->saveTask);
    if (save) {
        savWork_t *list = (savWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(save)));
        cursor = A2C_MEM(u16, A2C_ADDR(list), TITLE_SAVE_LIST_ROW);
        savSetListParam(list, 0);
    }
    ttlScreenEnterMenu(task);
    ttlScreenMoveCursor(work, TITLE_ROWS, TITLE_ROW_Y);
    work->cursor = cursor;
}

s32 ttlScreenEnterMenu(tskTask_t *task)
{
    ttlScreenWork_t *work = (ttlScreenWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(task)));
    work->cursor = 0;
    ttlScreenSetMenuText(work);
    work->cursorBarTask->visible = 0;
    setTaskFunc(task, ttlScreenMenu);
    return 1;
}

s32 ttlScreenEnterNewGame(tskTask_t *task)
{
    ttlScreenWork_t *work = (ttlScreenWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(task)));
    work->cursor = 0;
    ttlScreenSetNewGameText(work);
    work->cursorBarTask->visible = 0;
    setTaskFunc(task, ttlScreenNewGameMenu);
    ttlScreenMoveCursor(work, TITLE_SUBMENU_ROWS, TITLE_SUBMENU_Y);
    return 1;
}

/* NORMAL and EXPERT, Cross goes back to the menu. */
void ttlScreenNewGameMenu(tskTask_t *task)
{
    ttlScreenWork_t *work = (ttlScreenWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(task)));
    initTitleExtraTexts(work, 1);
    s16 shown = (s16)ttlScreenDrawTexts(work, NULL);
    drawTitleBackground(work);
    if (!ttlScreenSaveBusy(work)) {
        setTaskFunc(task, ttlScreenShowMenu);
        ttlScreenResetSave(work);
        return;
    }
    if (!shown)
        return;
    work->cursorBarTask->visible = 1;
    if (padTestTrigger(0, PAD_BIT_CROSS)) {
        sndPlaySeq(TITLE_SOUND_CANCEL);
        ttlScreenEnterMenu(task);
        return;
    }
    s16 cursor = (s16)work->cursor;
    if (!padTestTrigger(0, PAD_BIT_CIRCLE) || cursor >= TITLE_SUBMENU_ROWS) {
        ttlScreenMoveCursor(work, TITLE_SUBMENU_ROWS, TITLE_SUBMENU_Y);
        return;
    }
    sndPlaySeq(TITLE_SOUND_CONFIRM);
    work->result = cursor == 0 ? TITLE_RESULT_NEW_GAME : TITLE_RESULT_EXPERT;
    tskKill(work->saveTask);
    work->saveTask = NULL;
    setTaskFunc(task, ttlScreenIdle);
}

/* The CONFIG screen over the title: the menu hides until its task ends. */
static a2c_bool updateTitleConfig(ttlScreenWork_t *work)
{
    if (!title.config)
        return 0;
    if (title.config->active == 1)
        return 1;
    tskKill(title.config);
    title.config = NULL;
    return 0;
}

/* The menu: NEW GAME, LOAD GAME and CONTINUE (dim without a file), CONFIG and QUIT GAME. */
void ttlScreenMenu(tskTask_t *task)
{
    ttlScreenWork_t *work = (ttlScreenWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(task)));
    s32 enabled[TITLE_ROWS] = {1, 1, 1, 1, 1};
    for (u32 row = 0; row < 3; row++)
        enabled[row] = A2C_MEM(s32, A2C_ADDR(ttlMenuEnabledInit), 4 * row);
    initTitleExtraTexts(work, 0);
    drawTitleBackground(work);
    if (updateTitleConfig(work))
        return;
    if (!ttlScreenSaveBusy(work)) {
        setTaskFunc(task, ttlScreenShowMenu);
        ttlScreenResetSave(work);
        return;
    }
    if (!ttlScreenSaveReady(work)) {
        enabled[1] = enabled[2] = 0;
    } else {
        tskTask_t *save = getTaskIfActive(work->saveTask);
        tskTask_t *card = save ? getTaskIfActive(((savWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(save))))->cardTask) : NULL;
        if (card) {
            u32 cardWork = TASK_WORK(A2C_ADDR(card));
            enabled[1] = savCardHasEntry((s32)cardWork);
            enabled[2] = savCardGetFlags((savCardWork_t *)A2C_PTR(cardWork));
        }
    }
    if (!drawTitleMenuTexts(work, enabled))
        return;
    work->cursorBarTask->visible = 1;
    if (!padTestTrigger(0, PAD_BIT_CIRCLE)) {
        ttlScreenMoveCursor(work, TITLE_ROWS, TITLE_ROW_Y);
        return;
    }
    switch ((s16)work->cursor) {
    case TITLE_ROW_NEW_GAME:
        sndPlaySeq(TITLE_SOUND_CONFIRM);
        ttlScreenEnterNewGame(task);
        return;
    case TITLE_ROW_CONFIG:
        sndPlaySeq(TITLE_SOUND_CONFIRM);
        work->cursorBarTask->visible = 0;
        title.config = cfgOpenPortPages(CFG_PRIO);
        return;
    case TITLE_ROW_QUIT:
        sndPlaySeq(TITLE_SOUND_CONFIRM);
        smtRequestClose();
        return;
    }
    if (!ttlScreenHasSave(work)) {
        sndPlaySeq(TITLE_SOUND_NO_SAVE);
        setTaskFunc(task, ttlScreenSaveMsg);
        work->cursorBarTask->visible = 0;
        return;
    }
    sndPlaySeq(TITLE_SOUND_CONFIRM);
    tskKill(work->saveTask);
    work->saveTask = NULL;
    work->cursorBarTask->visible = 0;
    setTaskFunc(task, ttlScreenOpenLoad);
}

/* Rumble (docs/settings.md). The hooks add a rumble request and call the game's own function; off adds nothing. */
#define SHAKE_STEPS 10           /* animShakeStep_tbl1: x, y offsets of one cycle */
#define SHAKE_FULL_PIXELS 10     /* an offset this far is a shake at full level */
#define DAMAGE_BASE_LEVEL 30     /* any damage; the rest of the level follows the damage against max HP */
#define CHR_HERO 0
#define CHR_FIRST_DEMON 4        /* records 0-3 are the humans, 4-15 the party's demons, 16-23 the enemies */
#define BT_SIDE_PARTY 0
#define BT_CMD_ITEM 8            /* DAChrCmdGet: an item */
#define SKILL_CRITICAL_ID 105

/* The level of animShakeStep's cycle: its largest offset. */
static u32 getShakeLevel(void)
{
    s32 largest = 0;
    for (u32 i = 0; i < 2 * SHAKE_STEPS; i++) {
        s32 offset = A2C_MEM(s16, A2C_ADDR(animShakeStep_tbl1), 2 * i);
        if (offset < 0)
            offset = -offset;
        if (offset > largest)
            largest = offset;
    }
    return (u32)largest * RUMBLE_LEVEL_FULL / SHAKE_FULL_PIXELS;
}

/* The level of `damage` to `chr`: DAMAGE_BASE_LEVEL, up to full at the whole max HP. */
static u32 getDamageLevel(s32 chr, s32 damage)
{
    s32 maxHp = (s16)DAChrHpMaxGet(chr);
    if (maxHp <= 0 || damage >= maxHp)
        return RUMBLE_LEVEL_FULL;
    return DAMAGE_BASE_LEVEL + (u32)(RUMBLE_LEVEL_FULL - DAMAGE_BASE_LEVEL) * (u32)damage / (u32)maxHp;
}

/* evtPicTask's shake step (event command 7B, evtPicShake; also the dungeon's warp terminal picture): one request at
   the start of each cycle, so the rumble ends with the shake. */
s32 evtPicShakeStep(s16 x, s16 y, struct animShake_t *shake)
{
    if (smtGetRumble() == RUMBLE_ON && A2C_MEM(s32, A2C_ADDR(shake), 4) == 0)
        smtRumble(RUMBLE_SHAKE, getShakeLevel());
    return animShakeStep(x, y, shake);
}

/* The attacker used the skill Critical: a skill command, not an item or one of BtAtkAttackMain's weapon damage
   commands (D1BSubDamegeMake), whose use number is no skill. */
static u32 isCriticalUser(s32 user)
{
    static const s32 weaponCommands[] = {4, 5, 10};
    s32 cmd = DAChrCmdGet(user);
    for (u32 i = 0; i < sizeof weaponCommands / sizeof weaponCommands[0]; i++)
        if (cmd == weaponCommands[i])
            return 0;
    return cmd != BT_CMD_ITEM && DAChrUseNumGet(user) == SKILL_CRITICAL_ID;
}

/* BtAtkDamageApply's HP change of the target (btAtkWork). */
s16 btApplyHpChange(s32 chr, s16 value)
{
    if (smtGetRumble() == RUMBLE_ON && value < 0) {
        s32 damage = -value;
        if (isCriticalUser(A2C_MEM(s32, A2C_ADDR(btAtkWork), 0)))
            smtRumble(RUMBLE_CRITICAL, RUMBLE_LEVEL_FULL);
        else if (chr == CHR_HERO)
            smtRumble(RUMBLE_HERO_DAMAGE, getDamageLevel(chr, damage));
        else if ((s16)BtCharSideGet(chr) == BT_SIDE_PARTY)
            smtRumble(RUMBLE_PARTY_HIT, getDamageLevel(chr, damage));
    }
    return BtChrAddField16(chr, value);
}

/* BtAtk_Attack's death of the target. */
s32 btSetDead(s32 chr)
{
    if (smtGetRumble() == RUMBLE_ON && chr >= CHR_FIRST_DEMON)
        smtRumble(RUMBLE_DEMON_DEATH, RUMBLE_LEVEL_FULL);
    return D1BSubDeadSet(chr);
}

/* Difficulty (docs/settings.md): damage taken and dealt, battle EXP and macca, encounters, the game's expert mode. */
#define BT_ATK_ATTACKER 0
#define BT_ATK_TARGET 4
#define BT_ATK_VALUE 0x18
#define BT_STATUS_HIT_DEATH 1    /* btAtkStatusHit: an instant death, the damage is the target's HP */
#define DAMAGE_MAX 9999
#define SCALE_PS1 100            /* a scale of the PS1's value */
#define EVENT_BIT_EXPERT 0xF8    /* set by the title's NEW GAME > EXPERT, kept in saves */

/* Damage taken by a party member from a dungeon trap or floor: scaled, but not to a death the PS1 damage avoids. */
static s32 scaleFieldDamage(s32 chr, s32 damage)
{
    u32 percent = smtGetDamageTakenScale();
    s32 hp, scaled;
    if (percent == SCALE_PS1)
        return damage;
    hp = (s16)DAChrHpGet(chr);
    scaled = smtScalePercent(damage, percent);
    if (damage < hp && scaled >= hp)
        scaled = hp - 1;
    return scaled;
}

/* dngApplyTrapDamage's HP damage to a party member. */
void dngApplyTrapHpDamage(s32 chr, s32 damage)
{
    damage = scaleFieldDamage(chr, damage);
    if (smtGetRumble() == RUMBLE_ON && chr == CHR_HERO && damage > 0)
        smtRumble(RUMBLE_HERO_DAMAGE, getDamageLevel(chr, damage));
    if (smtHasScript())
        driver_damage(chr, damage, -1);
    D1M3DmgCal(chr, damage);
}

/* dngApplyFloorStatus's HP damage of a damage floor to a party member. */
void dngApplyFloorHpDamage(s32 chr, s32 damage)
{
    damage = scaleFieldDamage(chr, damage);
    if (smtHasScript())
        driver_damage(chr, damage, -1);
    D1M3DmgCal(chr, damage);
}

/* BtAtkDamageApply's message number: the damage of the hit on btAtkWork's target, which the caller then reads back
   from btAtkWork. An instant death keeps the target's HP as its damage. */
void btSetDamageArg(s32 value)
{
    s32 attacker = A2C_MEM(s32, A2C_ADDR(btAtkWork), BT_ATK_ATTACKER);
    s32 target = A2C_MEM(s32, A2C_ADDR(btAtkWork), BT_ATK_TARGET);
    u32 percent = (s16)BtCharSideGet(target) == BT_SIDE_PARTY ? smtGetDamageTakenScale() : smtGetDamageDealtScale();
    if (percent != SCALE_PS1 && value > 0 && A2C_MEM(s16, A2C_ADDR(btAtkStatusHit), 0) != BT_STATUS_HIT_DEATH) {
        value = smtScalePercent(value, percent);
        if (value > DAMAGE_MAX)
            value = DAMAGE_MAX;
        A2C_MEM(s32, A2C_ADDR(btAtkWork), BT_ATK_VALUE) = value;
    }
    if (smtHasScript())
        driver_damage(target, value, attacker);
    msgSetArgNum(value);
}

/* BattleEndCheck's EXP of a party member, added and shown by the caller. */
s32 btGetExpGain(s32 chr)
{
    return smtScalePercent(D1BSubExpBufGet(chr), smtGetExpGainScale());
}

/* BattleEndCheck's macca, added and shown by the caller. */
s32 btGetMoneyGain(void)
{
    return smtScalePercent(D1BSubMacBufGet(), smtGetMoneyGainScale());
}

/* dngUpdateEncount's step gain of the encounter count. Each step rolls 10 * D1RandGet() < count, so the chance
   grows with the steps and the steps to an encounter go with the inverse square root of the gain: the gain is scaled
   by the square of the rate. */
chrPar_t *dngAddEncount(s32 gain)
{
    u32 rate = smtGetEncounterRateScale();
    return DAEncountCal(smtScalePercent(smtScalePercent(gain, rate), rate));
}

/* m2dUpdateEncount's step gain: the 2D map meets an encounter once the count passes a roll between 105 and 255, so
   the steps go with the inverse of the gain. */
chrPar_t *m2dAddEncount(s32 gain)
{
    return DAEncountCal(smtScalePercent(gain, smtGetEncounterRateScale()));
}

/* GameLoop's frame start: sets the game's expert flag to the setting's mode (expert, or custom with play.expert), also
   over the title's choice and a loaded save. */
static void updateExpertMode(void)
{
    s32 expert = smtGetExpertMode() != 0;
    if (DAEventBitChk(EVENT_BIT_EXPERT) == expert)
        return;
    if (expert)
        DAEventBitOn(EVENT_BIT_EXPERT);
    else
        DAEventBitOff(EVENT_BIT_EXPERT);
}

/* The quit prompt (window close, runtime.cpp): the game's tasks pause and the frame shown last stays, copied each
   frame from the shown buffer into the drawn one, with a box asking YES or NO over it. Buffer i is at VRAM y 240 * i;
   gfxEndFrame shows the buffer gfxBeginFrame made active and draws the frame's OT into the other. */
extern u8 gfxFrame[];
#define GFX_FRAME_ACTIVE_BUFFER 4
#define UI_OT_BACK 49              /* gfxUiOt's 50 entries draw from the last */
#define QUIT_OT 1
#define QUIT_BOX_X 32
#define QUIT_BOX_Y 88
#define QUIT_BOX_W 256
#define QUIT_BOX_H 64
#define QUIT_TEXT_X 40
#define QUIT_TEXT_Y 100
#define QUIT_ANSWER_Y 128
#define QUIT_YES_X 104
#define QUIT_NO_X 200
#define QUIT_ANSWER_YES 0
#define QUIT_ANSWER_NO 1
#define QUIT_LARGE_TEXT_SIZE 24
#define ASCII_MODE_LINE 0          /* fontDrawAscii 8x16 with lower case (the Japanese game's font) */
#define FONT_MODE_LARGE 5
#define COLOR_ANSWER 1
#define COLOR_ANSWER_CHOSEN 5
#define PAD_BIT_TRIANGLE 12
#define PAD_BIT_RIGHT 5
#define PAD_BIT_LEFT 7
#define SOUND_MOVE 1
#define SOUND_CONFIRM 2
#define SOUND_CANCEL 3

static const char quitQuestion[] = "Are you sure you want to quit?";
static const char quitQuestionJa[] = "ゲームを終了しますか？";
static const char quitYes[] = "YES";
static const char quitNo[] = "NO";

static struct {
    a2c_bool shown;            /* the prompt was drawn since it was asked */
    u32 answer;                /* QUIT_ANSWER_ under the cursor */
    FontCode question[QUIT_LARGE_TEXT_SIZE]; /* the Japanese question, empty when a glyph is missing */
} quitPrompt;

/* Primitives the renderer reads must be in game memory: the frame's primitive buffer. */
static void *allocPrim(u32 size)
{
    u8 *prim = (u8 *)gfxGetPrimPtr();
    gfxSetPrimPtr(prim + size);
    return prim;
}

static void openQuitPrompt(void)
{
    quitPrompt.shown = 1;
    quitPrompt.answer = QUIT_ANSWER_NO;
    if (!smtEnglishText && !quitPrompt.question[0]) {
        FontChar missing = 0;
        u32 count = smtEncodeLargeText(quitQuestionJa, quitPrompt.question, QUIT_LARGE_TEXT_SIZE - 1, &missing);
        quitPrompt.question[count] = 0;
    }
}

/* Reads the pad for the answer: left and right move, Circle answers, Cross and Triangle answer NO. */
static void readQuitPrompt(void)
{
    if (padTestTrigger(0, PAD_BIT_LEFT) || padTestTrigger(0, PAD_BIT_RIGHT)) {
        quitPrompt.answer ^= 1;
        sndPlaySeq(SOUND_MOVE);
    }
    if (padTestTrigger(0, PAD_BIT_CIRCLE)) {
        sndPlaySeq(SOUND_CONFIRM);
        quitPrompt.shown = 0;
        smtAnswerQuit(quitPrompt.answer == QUIT_ANSWER_YES);
    } else if (padTestTrigger(0, PAD_BIT_CROSS) || padTestTrigger(0, PAD_BIT_TRIANGLE)) {
        sndPlaySeq(SOUND_CANCEL);
        quitPrompt.shown = 0;
        smtAnswerQuit(0);
    }
}

static void drawQuitPrompt(void)
{
    u32 active = A2C_MEM(u32, A2C_ADDR(gfxFrame), GFX_FRAME_ACTIVE_BUFFER);
    RECT shown = {0, (s16)(SCREEN_H * active), SCREEN_W, SCREEN_H};
    DR_MOVE *copy = allocPrim(sizeof(DR_MOVE));
    SetDrawMove(copy, &shown, 0, SCREEN_H * (active ^ 1));
    AddPrim((u32 *)A2C_PTR(A2C_MEM(u32, A2C_ADDR(gfxUiOt), 0)) + UI_OT_BACK, copy);
    if (smtEnglishText)
        fontDrawString((u16 *)quitQuestion, QUIT_TEXT_X, QUIT_TEXT_Y, FONT_MODE_LARGE, 0, 0, QUIT_OT);
    else if (quitPrompt.question[0])
        fontDrawString(quitPrompt.question, QUIT_TEXT_X, QUIT_TEXT_Y, FONT_MODE_LARGE, 0, 0, QUIT_OT);
    else
        fontDrawAscii((u16 *)quitQuestion, QUIT_TEXT_X, QUIT_TEXT_Y, ASCII_MODE_LINE, QUIT_OT);
    s16 yes = quitPrompt.answer == QUIT_ANSWER_YES ? COLOR_ANSWER_CHOSEN : COLOR_ANSWER;
    s16 no = quitPrompt.answer == QUIT_ANSWER_NO ? COLOR_ANSWER_CHOSEN : COLOR_ANSWER;
    fontDrawAscii((u16 *)quitYes, QUIT_YES_X, QUIT_ANSWER_Y, (s16)((yes << 8) | ASCII_MODE_SMALL), QUIT_OT);
    fontDrawAscii((u16 *)quitNo, QUIT_NO_X, QUIT_ANSWER_Y, (s16)((no << 8) | ASCII_MODE_SMALL), QUIT_OT);
    winBox_t *box = allocPrim(sizeof(winBox_t));
    winBoxInit(box, QUIT_BOX_X, QUIT_BOX_Y, QUIT_BOX_W, QUIT_BOX_H, QUIT_OT);
    winBoxDrawMode1(box);
}

/* A frame of GameLoop while the quit prompt shows: no task runs, so the game stands still. */
static void runQuitFrame(u32 script)
{
    if (!quitPrompt.shown)
        openQuitPrompt();
    smtBeforePadUpdate();
    if (script)
        driver_pad_update();
    else
        padUpdate();
    gfxBeginFrame();
    readQuitPrompt();
    if (quitPrompt.shown)
        drawQuitPrompt();
    DrawSync(0);
    smtEndDraw();
    if (script)
        driver_vblank(2);
    else
        VSync(2);
    gfxEndFrame();
    gfxSwapPrimBuf();
}

static a2c_bool isQuitShown(void)
{
    return quitPrompt.shown;
}

/* True while the quit prompt shows, for the driver. */
u32 smtIsQuitShown(void)
{
    return quitPrompt.shown;
}

/* The system menu (START on the field) with a fourth row, QUIT GAME, which closes the menu and opens the quit prompt.
   The game's rows: QUIT (the suspend save), LOAD, CONFIG. */
#define SYS_MENU_ROWS 4
#define SYS_MENU_GAME_ROWS 3
#define SYS_MENU_ROW_QUIT_GAME 3
#define SYS_MENU_FIRST_TEXT 0x297
#define SYS_MENU_KIND 4
#define SYS_MENU_X 0x7F
#define SYS_MENU_X_EN 0x8C
#define SYS_MENU_Y 0x29
#define SYS_MENU_W 0x63            /* the game's 0x42 for CONFIG, three letters more */
#define SYS_MENU_W_EN 0x3C         /* the English patch's 0x27 for "Config" */
#define SYS_MENU_COLOR 5
#define SYS_MENU_PRIO 0xC00000
#define SYS_MENU_STATE_OPEN 0
#define SYS_MENU_STATE_SHOWN 1
#define SYS_MENU_CHOSEN 1          /* winMenuWork_t result; 0 and 2 close */
#define PAD_BIT_START 3

extern u8 bootSysMenuProcQuit[];
extern u8 bootSysMenuProcRestart[];
extern u8 bootSysMenuProcConfig[];

static const char sysMenuQuitGame[] = "Quit game";
static u16 sysMenuQuitGameJa[] = {FONT_LETTER('Q'), FONT_LETTER('U'), FONT_LETTER('I'), FONT_LETTER('T'), FONT_SPACE,
    FONT_LETTER('G'), FONT_LETTER('A'), FONT_LETTER('M'), FONT_LETTER('E'), 0};
static u16 *sysMenuTexts[SYS_MENU_ROWS];

tskTask_t *bootSysMenuOpenWindow(bootSysMenuWork_t *work)
{
    for (u32 row = 0; row < SYS_MENU_GAME_ROWS; row++)
        sysMenuTexts[row] = work->texts[row] = msgGetText1(SYS_MENU_FIRST_TEXT + row);
    sysMenuTexts[SYS_MENU_ROW_QUIT_GAME] = smtEnglishText ? (u16 *)sysMenuQuitGame : sysMenuQuitGameJa;
    return winMenuOpen(SYS_MENU_KIND, smtEnglishText ? SYS_MENU_X_EN : SYS_MENU_X, SYS_MENU_Y,
        smtEnglishText ? SYS_MENU_W_EN : SYS_MENU_W, SYS_MENU_ROWS, 0, A2C_ADDR(sysMenuTexts), SYS_MENU_ROWS,
        SYS_MENU_COLOR, SYS_MENU_PRIO, 0, 0, 1);
}

/* The system menu task: Triangle shows the row's caption, START closes; a chosen game row runs its step. */
void bootUpdateSysMenu(tskTask_t *task)
{
    static const u8 *const steps[SYS_MENU_GAME_ROWS] = {bootSysMenuProcQuit, bootSysMenuProcRestart,
        bootSysMenuProcConfig};
    bootSysMenuWork_t *work = (bootSysMenuWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(task)));
    if (work->state == SYS_MENU_STATE_OPEN) {
        work->menuTask = bootSysMenuOpenWindow(work);
        padResetAll();
        work->state++;
    } else if (work->state != SYS_MENU_STATE_SHOWN) {
        return;
    }
    winMenuWork_t *menu = (winMenuWork_t *)A2C_PTR(TASK_WORK(A2C_ADDR(work->menuTask)));
    if (padTestTrigger(0, PAD_BIT_TRIANGLE))
        work->showCaption ^= 1;
    if (padTestTrigger(0, PAD_BIT_START))
        menu->result = 0;
    if (work->showCaption && menu->cursor < SYS_MENU_GAME_ROWS)
        bootSysMenuDrawCaption(work, menu->cursor);
    if (!menu->finished)
        return;
    if (menu->result == SYS_MENU_CHOSEN && menu->cursor < SYS_MENU_GAME_ROWS) {
        A2C_MEM(u32, A2C_ADDR(task), 0) = A2C_MEM(u32, A2C_ADDR(steps[menu->cursor]), 0);
    } else if (menu->result <= 2) {
        work->closed = 1;
        hudSetModes(0, 1, scnGetMode() == 0, 0, 0);
        fadeStart(0, 0, SCREEN_W, SCREEN_H, 0x40404040, 0, 2, 8, 0x18);
        if (menu->result == SYS_MENU_CHOSEN)
            smtRequestClose();
    }
    tskKill(work->menuTask);
    work->menuTask = NULL;
    work->state = SYS_MENU_STATE_OPEN;
}

/* The 2D map. m2dDrawMap draws a 20 x 15 grid of 16 pixel tiles into the frame's buffers, the base layer and on two
   layer maps (Get2dBgNo 3) the layer over it. With widescreen the view keeps inside the area where the area is wide
   enough and is centered on it otherwise: the tiles and the hero marker move by the difference, and the columns past
   the 4:3 frame go to the renderer as draws only the wide picture has. */
extern u8 m2dInitScroll_tbl[];
void smtAddWideRange(u32 start, u32 size);
void smtAddWideDraws(u32 anchor, const u32 *words, u32 count);
void smtAddWideFrameRange(u32 start, u32 size, s32 inset, u32 color);
void smtAddWideSpreadRange(u32 start, u32 size);
void smtAddWidePanel(u32 start, u32 size);

#define M2D_CAMERA_X 40          /* s16 map column at the grid's left edge */
#define M2D_CAMERA_Y 42
#define M2D_MUTE 48              /* u8 SsGetMute, passed to the hero marker */
#define M2D_FRAMES 0x34          /* m2dMapFrame_t[2] */
#define M2D_FRAME_SIZE 0x4250
#define M2D_FRAME_TILES 0x0000   /* SPRT_16[300], base layer */
#define M2D_FRAME_MODES 0x12C0   /* DR_MODE[300] */
#define M2D_FRAME_OVER_TILES 0x20D0
#define M2D_FRAME_OVER_MODES 0x3390
#define M2D_FRAME_BACKDROP 0x41FC  /* POLY_G4[2], the backdrop inside the view frame */
#define M2D_BACKDROP_SIZE 0x48
#define M2D_FLIP 0x84D8          /* u8 the frame drawn next */
#define M2D_SCROLL_DIR_X 0x84E2  /* s16 */
#define M2D_SCROLL_DIR_Y 0x84E4
#define M2D_MARKER_X 0x84E8      /* s16 the hero marker's screen position */
#define M2D_MARKER_Y 0x84EA
#define M2D_CLAMP 0x84EC         /* u8 bits 1, 2: the hero at an x clamp (the marker moves); 4, 8: y */
#define M2D_RUN 0x84ED           /* u8 2 while running */
#define M2D_LAYER_ANIM 0x8501    /* s8 the over layer's palette step, 0-11 */
#define M2D_REGION 0x852E        /* u8 row of m2dInitScroll_tbl */
#define M2D_CLAMP_X 3
#define M2D_CLAMP_Y 0xC
#define MAP_COLUMNS 20
#define MAP_ROWS 15
#define MAP_TILE 16
#define MAP_SIZE 128             /* tiles a side */
#define MAP_OVER_ROW 0x80        /* the over layer's rows follow the base layer's */
#define MAP_OT 0x22
#define MAP_COLOR 0x80808080u
#define MAP_LAYERS 3             /* Get2dBgNo of a two layer map */
#define MAP_REGIONS 4            /* clamp table rows with a clamp */
#define MAP_MARKER_COLUMN 9      /* the hero's column when the view is not clamped */
#define MAP_GLOW_X1 45           /* Map2DhuDsp's glow covers these cells */
#define MAP_GLOW_X2 53
#define MAP_GLOW_Y1 77
#define MAP_GLOW_Y2 85
#define MAP_SPRITE_X 0xA0        /* gfxAddSprite16 takes positions from the screen center */
#define MAP_SPRITE_Y 0x46
#define MAP_HUD_CURSOR 0x14      /* hudState: the marker task; its work at +52 holds two POLY_FT4 52 bytes apart */
#define MAP_CURSOR_WORK 52
#define MAP_CURSOR_PACKETS 104
#define MAP_WIDE_WORDS 5         /* a wide draw: DR_MODE's two words, then SPRT_16's three */
#define MAP_WIDE_MAX 1024

typedef struct {
    u8 u, v;
    u16 clut, page;
} MapTile;

/* The texture of tile `id`; `palette` 0 for the base layer, 2 for the over layer (3 for its tiles past 255). */
static MapTile getMapTile(s32 id, s16 palette)
{
    MapTile tile;
    s16 texture = (s16)id;
    tile.page = 5;
    if ((s16)id >= 256) {
        texture = (s16)(id & 0xFF);
        tile.page = 6;
        if (palette == 2)
            palette = 3;
    }
    tile.u = (u8)(((texture % 16) << 4) & 0xF0);
    tile.v = (u8)(((texture / 16) << 4) & 0xF0);
    tile.clut = m2dGetTileClut((s16)id, palette);
    return tile;
}

static void addMapTile(u32 frame, s32 index, s16 x, s16 y, s32 id, a2c_bool over)
{
    MapTile tile = getMapTile(id, over ? 2 : 0);
    u32 sprite = frame + (over ? M2D_FRAME_OVER_TILES : M2D_FRAME_TILES) + (u32)index * 16;
    gfxAddSprite16(x, y, tile.u, tile.v, MAP_COLOR, tile.clut, MAP_OT, (SPRT_16 *)A2C_PTR(sprite));
    if (over)
        A2C_MEM(u8, sprite, 7) |= 2;
    gfxAddDrawMode(0, 1, tile.page, NULL, MAP_OT,
        (DR_MODE *)A2C_PTR(frame + (over ? M2D_FRAME_OVER_MODES : M2D_FRAME_MODES) + (u32)index * 12));
}

static a2c_bool isGlowCell(s32 x, s32 y)
{
    return (x == MAP_GLOW_X1 || x == MAP_GLOW_X2) && (y == MAP_GLOW_Y1 || y == MAP_GLOW_Y2);
}

/* The area's columns: the clamp table's range plus the 4:3 view's columns either side of the hero. The 4:3 game
   never shows a column outside them. 0 for a region without a clamp. */
static a2c_bool getAreaColumns(u32 work, s32 *first, s32 *last)
{
    u32 region = A2C_MEM(u8, work, M2D_REGION);
    if (region >= MAP_REGIONS)
        return 0;
    *first = A2C_MEM(u8, A2C_ADDR(m2dInitScroll_tbl), region * 4) - MAP_MARKER_COLUMN;
    *last = A2C_MEM(u8, A2C_ADDR(m2dInitScroll_tbl), region * 4 + 2) + MAP_COLUMNS - 1 - MAP_MARKER_COLUMN;
    if (*first < 0)
        *first = 0;
    if (*last >= MAP_SIZE)
        *last = MAP_SIZE - 1;
    return 1;
}

/* How far the wide view moves the map right of where the game's camera puts it: kept inside the area's columns,
   centered on a narrower area. */
static s32 getMapShift(u32 work, s32 offsetX, s32 margin)
{
    s32 first, last;
    if (!getAreaColumns(work, &first, &last))
        return 0;
    s32 areaLeft = first * MAP_TILE;
    s32 areaRight = (last + 1) * MAP_TILE;
    s32 width = SCREEN_W + 2 * margin;
    s32 left = A2C_MEM(s16, work, M2D_CAMERA_X) * MAP_TILE - offsetX - margin;
    s32 target;
    if (areaRight - areaLeft >= width)
        target = left < areaLeft ? areaLeft : left > areaRight - width ? areaRight - width : left;
    else
        target = areaLeft - (width - (areaRight - areaLeft)) / 2;
    return left - target;
}

typedef struct {
    u32 words[MAP_WIDE_MAX * MAP_WIDE_WORDS];
    u32 count;
} WideTiles;

static void addWideTile(WideTiles *tiles, s32 x, s32 y, s32 id, a2c_bool over)
{
    if (tiles->count == MAP_WIDE_MAX)
        return;
    MapTile tile = getMapTile(id, over ? 2 : 0);
    u32 *words = &tiles->words[tiles->count++ * MAP_WIDE_WORDS];
    words[0] = 0xE1000200u | (tile.page & 0x9FFu);
    words[1] = 0xE2000000u;
    words[2] = (over ? 0x7E000000u : 0x7C000000u) | (MAP_COLOR & 0xFFFFFFu);
    words[3] = ((u32)(x - MAP_SPRITE_X) & 0xFFFFu) | ((u32)(y - MAP_SPRITE_Y) & 0xFFFFu) << 16;
    words[4] = tile.u | (u32)tile.v << 8 | (u32)tile.clut << 16;
}

/* The tiles of the wide view outside the 4:3 grid, black past the area's columns and the map's edges. */
static void addWideTiles(u32 work, u32 frame, s32 margin, s32 cameraX, s32 cameraY, s32 offsetX, s32 offsetY,
    a2c_bool layers)
{
    static WideTiles tiles;
    s32 areaFirst = 0, areaLast = MAP_SIZE - 1;
    getAreaColumns(work, &areaFirst, &areaLast);
    s32 firstColumn = -((margin + offsetX + MAP_TILE - 1) / MAP_TILE) - 1;
    s32 lastColumn = (SCREEN_W + margin - offsetX) / MAP_TILE;
    s32 firstRow = offsetY > 0 ? -1 : 0;
    s32 lastRow = offsetY < 0 ? MAP_ROWS : MAP_ROWS - 1;
    for (s32 layer = 0; layer <= (layers ? 1 : 0); layer++) {
        tiles.count = 0;
        for (s32 row = firstRow; row <= lastRow; row++) {
            for (s32 column = firstColumn; column <= lastColumn; column++) {
                s32 x = cameraX + column, y = cameraY + row;
                s32 left = offsetX + column * MAP_TILE;
                if (column >= 0 && column < MAP_COLUMNS)
                    continue;
                if (left + MAP_TILE <= -margin || left >= SCREEN_W + margin)
                    continue;
                if (x < areaFirst || x > areaLast || y < 0 || y >= MAP_SIZE)
                    continue;
                addWideTile(&tiles, left, offsetY + row * MAP_TILE, m2dGetTileId(x, y + (layer ? MAP_OVER_ROW : 0)),
                    layer != 0);
            }
        }
        smtAddWideDraws(frame + (layer ? M2D_FRAME_OVER_TILES : M2D_FRAME_TILES), tiles.words,
            tiles.count * MAP_WIDE_WORDS);
    }
}

void m2dDrawMap(void)
{
    u32 work = A2C_MEM(u32, A2C_ADDR(m2dWork), 0);
    s16 bg = (s16)Get2dBgNo();
    u32 frame = work + M2D_FRAMES + A2C_MEM(u8, work, M2D_FLIP) * M2D_FRAME_SIZE;
    s16 offset[2] = {0, 0};  /* the tiles' move in the step, read by Map2DhuDsp */
    s16 markerX = 0, markerY = 0;
    s16 count = A2C_MEM(s16, work, M2D_SCROLL_COUNT);
    if (count != -1) {
        s16 steps = (s16)((A2C_MEM(s8, work, M2D_RUN) == 2 ? 4 : 8) - count);
        s16 moveX = (s16)(A2C_MEM(s16, work, M2D_SCROLL_DIR_X) * steps);
        s16 moveY = (s16)(A2C_MEM(s16, work, M2D_SCROLL_DIR_Y) * steps);
        if (A2C_MEM(u8, work, M2D_CLAMP) & M2D_CLAMP_X)
            markerX = moveX;
        else
            offset[0] = moveX;
        if (A2C_MEM(u8, work, M2D_CLAMP) & M2D_CLAMP_Y)
            markerY = moveY;
        else
            offset[1] = moveY;
    }
    s32 margin = smtGetWideMargin();
    s32 shift = margin ? getMapShift(work, offset[0], margin) : 0;
    /* With a shift the grid starts at the column whose tile covers the 4:3 frame's left edge. */
    s32 skip = 0;
    s16 tileX = offset[0];
    if (shift) {
        skip = (offset[0] + shift) / MAP_TILE;
        tileX = (s16)(offset[0] + shift - skip * MAP_TILE);
    }
    s32 cameraX = A2C_MEM(s16, work, M2D_CAMERA_X) - skip;
    A2C_MEM(u8, work, M2D_MUTE) = (u8)SsGetMute();
    hudSetMapCursorPos((s16)(A2C_MEM(s16, work, M2D_MARKER_X) - markerX + shift),
        (s16)(A2C_MEM(s16, work, M2D_MARKER_Y) - markerY), A2C_MEM(u8, work, M2D_MUTE));
    if (bg == MAP_LAYERS) {
        if (++A2C_MEM(s8, work, M2D_LAYER_ANIM) == 12)
            A2C_MEM(u8, work, M2D_LAYER_ANIM) = 0;
        for (s32 i = 0; i < MAP_COLUMNS * MAP_ROWS; i++) {
            s32 column = i % MAP_COLUMNS, row = i / MAP_COLUMNS;
            s32 id = m2dGetTileId(cameraX + column, A2C_MEM(s16, work, M2D_CAMERA_Y) + row + MAP_OVER_ROW);
            addMapTile(frame, i, (s16)(tileX + column * MAP_TILE), (s16)(offset[1] + row * MAP_TILE), id, 1);
        }
    }
    s16 glowOffset[2] = {(s16)(offset[0] + shift), offset[1]};
    s32 glow = 0;
    for (s32 i = 0; i < MAP_COLUMNS * MAP_ROWS; i++) {
        s32 column = i % MAP_COLUMNS, row = i / MAP_COLUMNS;
        s32 x = cameraX + column, y = A2C_MEM(s16, work, M2D_CAMERA_Y) + row;
        if (!glow && isGlowCell(x, y)) {
            u16 cell[2] = {(u16)(column - skip), (u16)row};
            glow = Map2DhuDsp(cell, (u16 *)glowOffset, (u8 *)A2C_PTR(frame));
        }
        addMapTile(frame, i, (s16)(tileX + column * MAP_TILE), (s16)(offset[1] + row * MAP_TILE), m2dGetTileId(x, y), 0);
    }
    if (margin) {
        s32 cameraY = A2C_MEM(s16, work, M2D_CAMERA_Y);
        for (s32 row = 0; !glow && row < MAP_ROWS; row++) {
            for (s32 column = -MAP_COLUMNS; !glow && column < 2 * MAP_COLUMNS; column++) {
                s32 left = tileX + column * MAP_TILE;
                if ((column >= 0 && column < MAP_COLUMNS) || left + MAP_TILE <= -margin ||
                    left >= SCREEN_W + margin || !isGlowCell(cameraX + column, cameraY + row))
                    continue;
                u16 cell[2] = {(u16)(column - skip), (u16)row};
                glow = Map2DhuDsp(cell, (u16 *)glowOffset, (u8 *)A2C_PTR(frame));
            }
        }
        addWideTiles(work, frame, margin, cameraX, cameraY, tileX, offset[1], bg == MAP_LAYERS);
        smtAddWideRange(work + M2D_FRAMES, 2 * M2D_FRAME_SIZE);
        for (u32 flip = 0; flip < 2; flip++)
            smtAddWideSpreadRange(work + M2D_FRAMES + flip * M2D_FRAME_SIZE + M2D_FRAME_BACKDROP, M2D_BACKDROP_SIZE);
        u32 cursor = A2C_MEM(u32, A2C_ADDR(hudState), MAP_HUD_CURSOR);
        if (cursor)
            smtAddWideRange(A2C_MEM(u32, cursor, MAP_CURSOR_WORK), MAP_CURSOR_PACKETS);
    }
    m2dDrawBackdrop();
    A2C_MEM(u8, work, M2D_FLIP) ^= 1;
}

/* The view frame (hudViewFrameTask) is the frame art around the 4:3 picture in the field, the 2D map and battle:
   per flip 4 POLY_FT4 edges, 4 SPRT_16 corners and a DR_MODE. With widescreen its pieces move out to the screen's
   edges and the top and bottom edges stretch; below a 3D view its sides widen in its colour up to the panels. The
   HUD panels (moon, money, MAG, compass and area name, encounter gauge) move to the wide picture's edge on their
   side, their text with them. */
#define HUD_VIEW_FRAME 0x18       /* hudState: the view frame task */
#define VIEW_FRAME_PACKETS 472    /* both flips */
#define VIEW_FRAME_WIDTH 16
#define VIEW_FRAME_COLOR 0x313129 /* 24-bit BGR */
#define TASK_TYPE 0x18            /* u32 the id tskCreate gave it */

static const struct {
    u32 slot;  /* in hudState */
    u32 type;
    u32 size;  /* its work, which holds its packets */
} wideHudPanels[] = {
    {0x00, 0xE3000000, 0x24C}, /* moon */
    {0x04, 0xE4000000, 0x128}, /* money */
    {0x08, 0xE5000000, 0x190}, /* MAG */
    {0x0C, 0xE7000000, 0x12C}, /* compass and area name */
    {0x10, 0xE6000000, 0x194}, /* encounter gauge */
};

static void addWideHud(void)
{
    if (!smtGetWideMargin())
        return;
    u32 task = A2C_MEM(u32, A2C_ADDR(hudState), HUD_VIEW_FRAME);
    if (task && A2C_MEM(u32, task, TASK_FUNC) == A2C_ADDR(hudViewFrameTask))
        smtAddWideFrameRange(TASK_WORK(task), VIEW_FRAME_PACKETS, VIEW_FRAME_WIDTH, VIEW_FRAME_COLOR);
    for (u32 i = 0; i < sizeof(wideHudPanels) / sizeof(wideHudPanels[0]); i++) {
        task = A2C_MEM(u32, A2C_ADDR(hudState), wideHudPanels[i].slot);
        if (task && A2C_MEM(u32, task, TASK_TYPE) == wideHudPanels[i].type)
            smtAddWidePanel(TASK_WORK(task), wideHudPanels[i].size);
    }
}

/* dngBuildView bounds the cells dngFloodVisible may reach with a mask per view (dngViewMasks: 11x11 bytes around the
   player, 2 out of view, 7 the far rows). With widescreen the masks widen by VIEW_MASK_WIDEN cells in front of the
   player, so the flood also reaches the cells the wide picture shows past the 4:3 edges. The flood still stops at
   walls; off, the masks are the original's. */
#define VIEW_MASK_COUNT 20
#define VIEW_MASK_SIDE 11
#define VIEW_MASK_SIZE (VIEW_MASK_SIDE * VIEW_MASK_SIDE)
#define VIEW_MASK_CENTRE 5
#define VIEW_MASK_WIDEN 2
#define VIEW_CELL_OUT 2
#define VIEW_CELL_FAR 7
#define VIEW_CELL_IN 0

static struct {
    a2c_bool read;
    u8 original[VIEW_MASK_COUNT][VIEW_MASK_SIZE];
    u8 wide[VIEW_MASK_COUNT][VIEW_MASK_SIZE];
} viewMasks;

static a2c_bool isViewMaskSource(u8 cell)
{
    return cell != VIEW_CELL_OUT && cell != VIEW_CELL_FAR;
}

/* `mask` widened by VIEW_MASK_WIDEN cells next to its cells in view, on the side of its far rows. */
static void widenViewMask(const u8 *mask, u8 *wide)
{
    s32 dirX = 0, dirY = 0;
    for (s32 i = 0; i < VIEW_MASK_SIZE; i++) {
        wide[i] = mask[i];
        if (mask[i] == VIEW_CELL_FAR) {
            dirX += i % VIEW_MASK_SIDE - VIEW_MASK_CENTRE;
            dirY += i / VIEW_MASK_SIDE - VIEW_MASK_CENTRE;
        }
    }
    if (!dirX && !dirY)
        return;
    for (s32 step = 0; step < VIEW_MASK_WIDEN; step++) {
        u8 before[VIEW_MASK_SIZE];
        for (s32 i = 0; i < VIEW_MASK_SIZE; i++)
            before[i] = wide[i];
        for (s32 y = 0; y < VIEW_MASK_SIDE; y++) {
            for (s32 x = 0; x < VIEW_MASK_SIDE; x++) {
                s32 i = y * VIEW_MASK_SIDE + x;
                if (before[i] != VIEW_CELL_OUT ||
                    (x - VIEW_MASK_CENTRE) * dirX + (y - VIEW_MASK_CENTRE) * dirY < 0)
                    continue;
                if ((x > 0 && isViewMaskSource(before[i - 1])) ||
                    (x < VIEW_MASK_SIDE - 1 && isViewMaskSource(before[i + 1])) ||
                    (y > 0 && isViewMaskSource(before[i - VIEW_MASK_SIDE])) ||
                    (y < VIEW_MASK_SIDE - 1 && isViewMaskSource(before[i + VIEW_MASK_SIDE])))
                    wide[i] = VIEW_CELL_IN;
            }
        }
    }
}

/* Writes the masks widescreen wants when they differ, so a save state keeps whichever it was saved with. */
static void setWideViewMasks(a2c_bool wide)
{
    if (!viewMasks.read) {
        for (u32 i = 0; i < VIEW_MASK_COUNT; i++) {
            u32 mask = A2C_MEM(u32, A2C_ADDR(dngViewMasks), 4 * i);
            for (u32 k = 0; k < VIEW_MASK_SIZE; k++)
                viewMasks.original[i][k] = A2C_MEM(u8, mask, k);
            widenViewMask(viewMasks.original[i], viewMasks.wide[i]);
        }
        viewMasks.read = 1;
    }
    for (u32 i = 0; i < VIEW_MASK_COUNT; i++) {
        u32 mask = A2C_MEM(u32, A2C_ADDR(dngViewMasks), 4 * i);
        const u8 *want = wide ? viewMasks.wide[i] : viewMasks.original[i];
        for (u32 k = 0; k < VIEW_MASK_SIZE; k++)
            if (A2C_MEM(u8, mask, k) != want[k])
                A2C_MEM(u8, mask, k) = want[k];
    }
}

/* dngDraw's sorts. GsTMDfastTG3L, TG4L and their fog variants drop a polygon on a GTE FLAG error, which near the
   camera leaves the wide picture's floor short beside the lower HUD. With widescreen, after GsSortObject4J the
   polygons of the groups those functions drew are clipped to the near plane and drawn (near_clip.cpp). */
extern u8 GsFCALL4[];
extern u8 GsLMODE[];
extern u8 GsOUT_PACKET_P[];
extern u8 _gs_attr_loff[];
extern u8 _gs_attr_lmode[];
extern u8 _gs_attr_fog[];
extern u8 _gs_attr_semitrans[];
extern u8 _gs_sort_ot[];
extern u8 gfxPacketArea[];
u32 smtClipNearPolygons(u32 polygons, u32 count, u32 kind, u32 vertices, u32 normals, u32 packet, u32 packetEnd,
    u32 hidden, u32 hiddenEnd, u32 ot, s32 shift, u32 semitrans);
void smtSetNearHiddenArea(u32 area, u32 size);

#define TMD_MODE_FIRST 0x20
#define TMD_MODES 30
#define TMD_GT3 0x34
#define TMD_GT4 0x3C
#define TMD_GRADATION 4
#define FCALL_TG3 0x60   /* GsFCALL4 tg3[div][light mode] */
#define FCALL_TG4 0xE0
#define FCALL_DIV_SIZE 12
#define SCENE_OT_NEAR_CUT 70  /* the scene OT entry gfxEndFrame ends the walk at */
#define CLIP_QUAD 1
#define CLIP_FOG 2

/* Bytes per polygon by TMD mode - TMD_MODE_FIRST, without and with gradation; 0: GsSortObject4J has no function. */
static const u8 tmdPolygonSize[TMD_MODES][2] = {
    {16, 24}, {16, 16}, {0, 0}, {0, 0}, {24, 24}, {28, 28}, {0, 0}, {0, 0},
    {20, 32}, {16, 16}, {0, 0}, {0, 0}, {32, 32}, {32, 32}, {0, 0}, {0, 0},
    {20, 28}, {24, 24}, {0, 0}, {0, 0}, {28, 28}, {36, 36}, {0, 0}, {0, 0},
    {24, 36}, {28, 28}, {0, 0}, {0, 0}, {36, 36}, {48, 48},
};

/* GsSortObject4J's light mode: 0 lit, 1 lit with fog, 2 unlit. */
static u32 getSortLightMode(void)
{
    if (A2C_MEM(u32, A2C_ADDR(_gs_attr_loff), 0) == 1)
        return 2;
    u32 fog = A2C_MEM(u32, A2C_ADDR(_gs_attr_fog), 0);
    if (fog == 0)
        return A2C_MEM(u32, A2C_ADDR(GsLMODE), 0) & 1;
    return fog == 1 ? A2C_MEM(u32, A2C_ADDR(_gs_attr_lmode), 0) & 1 : 0;
}

/* The clip kind of a group GsSortObject4J drew with `function`, or -1 for other functions. */
static s32 getClipKind(u32 function)
{
    if (function == A2C_ADDR(GsTMDfastTG3L))
        return 0;
    if (function == A2C_ADDR(GsTMDfastTG3LFG))
        return CLIP_FOG;
    if (function == A2C_ADDR(GsTMDfastTG4L))
        return CLIP_QUAD;
    if (function == A2C_ADDR(GsTMDfastTG4LFG))
        return CLIP_QUAD | CLIP_FOG;
    return -1;
}

static a2c_bool sceneSortedNear;
static u32 sceneNearLink;

/* The wide view masks sort more cells than gfxPacketArea's 96000 bytes per frame buffer hold, and its packets ran on
   into gfxUiOtBufs and gfxPrimBufs. With widescreen the frame's packets go to an area of the port's instead; the
   most measured is 110708 bytes (4:3 at most 56500). */
#define PACKET_AREA_SIZE 96000
#define WIDE_PACKET_AREA_SIZE 0x30000
static u8 widePacketArea[2][WIDE_PACKET_AREA_SIZE] SMT_GAME_DATA;
static u32 packetBuffer;
static u32 packetAreaEnd;

static void setPacketArea(a2c_bool wide)
{
    packetBuffer = (u32)GsGetActiveBuff();
    if (!wide) {
        packetAreaEnd = A2C_ADDR(gfxPacketArea) + (packetBuffer + 1) * PACKET_AREA_SIZE;
        return;
    }
    GsSetWorkBase(widePacketArea[packetBuffer]);
    packetAreaEnd = A2C_ADDR(widePacketArea[packetBuffer]) + WIDE_PACKET_AREA_SIZE;
}

/* The near polygons' parts outside the frame's view, which only frame interpolation draws: packets apart from the
   game's, one area per frame buffer as gfxPacketArea, so they never take its packet space. */
#define NEAR_HIDDEN_SIZE 0xC000
static u8 nearHiddenArea[2][NEAR_HIDDEN_SIZE] SMT_GAME_DATA;
static u32 nearHiddenPacket SMT_GAME_DATA;
static u32 nearHiddenEnd;

static void clipNearPolygons(u32 object, u32 ot, s32 shift)
{
    if ((s32)A2C_MEM(u32, object, 0) < 0)
        return;
    u32 model = A2C_MEM(u32, object, 8);
    u32 vertices = A2C_MEM(u32, model, 0), normals = A2C_MEM(u32, model, 8);
    u32 group = A2C_MEM(u32, model, 16), left = A2C_MEM(u32, model, 20);
    u32 div = A2C_MEM(u32, A2C_ADDR(_gs_sort_ot), 0) != 0;
    u32 slot = div * FCALL_DIV_SIZE + getSortLightMode() * 4;
    u32 semitrans = A2C_MEM(u32, A2C_ADDR(_gs_attr_semitrans), 0);
    u32 packet = A2C_MEM(u32, A2C_ADDR(GsOUT_PACKET_P), 0);
    if (!sceneSortedNear) {
        nearHiddenPacket = A2C_ADDR(nearHiddenArea[packetBuffer]);
        nearHiddenEnd = nearHiddenPacket + NEAR_HIDDEN_SIZE;
        smtSetNearHiddenArea(A2C_ADDR(nearHiddenArea), sizeof(nearHiddenArea));
    }
    while (left) {
        u32 count = A2C_MEM(u16, group, 0);
        u32 mode = (A2C_MEM(u8, group, 3) & 0xFD) - TMD_MODE_FIRST;
        if (mode >= TMD_MODES || !count || count > left)
            return;
        u32 size = tmdPolygonSize[mode][(A2C_MEM(u16, group, 2) & TMD_GRADATION) != 0];
        if (!size)
            return;
        s32 kind = -1;
        if (mode + TMD_MODE_FIRST == TMD_GT3 || mode + TMD_MODE_FIRST == TMD_GT4) {
            u32 table = mode + TMD_MODE_FIRST == TMD_GT3 ? FCALL_TG3 : FCALL_TG4;
            kind = getClipKind(A2C_MEM(u32, A2C_ADDR(GsFCALL4), table + slot));
        }
        if (kind >= 0)
            packet = smtClipNearPolygons(group, count, (u32)kind, vertices, normals, packet, packetAreaEnd,
                A2C_ADDR(&nearHiddenPacket), nearHiddenEnd, ot, shift, semitrans);
        group += count * size;
        left -= count;
    }
    A2C_MEM(u32, A2C_ADDR(GsOUT_PACKET_P), 0) = packet;
}

void dngSortObject(u32 *object, s32 ot, s32 shift, s32 *work)
{
    GsSortObject4J(object, ot, shift, work);
    if (smtGetWideMargin()) {
        clipNearPolygons(A2C_ADDR(object), (u32)ot, shift);
        sceneSortedNear = 1;
    }
}

/* gfxEndFrame ends the scene OT's walk at entry 70, so nothing nearer than that depth draws. In widescreen after
   dngDraw the walk goes on to entry 0, as the near polygons show beside the panels and at the wide edges. */
static u32 *getSceneOt(void)
{
    return (u32 *)A2C_PTR(A2C_MEM(u32, A2C_ADDR(gfxFrame), 0));
}

void gfxDrawFrameEnv(u32 *ot)
{
    sceneNearLink = getSceneOt()[SCENE_OT_NEAR_CUT];
    DrawOTag(ot);
}

void gfxDrawSceneOt(u32 *ot)
{
    if (sceneSortedNear && smtGetWideMargin())
        getSceneOt()[SCENE_OT_NEAR_CUT] = sceneNearLink;
    sceneSortedNear = 0;
    DrawOTag(ot);
}

/* The game's libc writers with their PS1 loops and return values. The ranges are checked first, so a bad address
   aborts naming it instead of writing host memory. */
#define PC_BZERO 0x8009C6BCu
#define PC_MEMCPY 0x8009C72Cu
#define PC_MEMMOVE 0x8009C76Cu
#define PC_MEMSET 0x8009C7DCu
#define PC_STRCAT 0x8009C84Cu
#define PC_STRCPY 0x8009C96Cu
#define PC_STRNCAT 0x8009C9FCu
#define PC_STRNCPY 0x8009CAFCu

/* The length of the string at s, its first byte checked as a read by pc. */
static u32 getCheckedLength(u32 s, u32 pc)
{
    a2cCheckRange(s, 1, A2C_READ, pc);
    u32 n = 0;
    while (A2C_MEM(u8, s, n) != 0)
        n++;
    a2cCheckRange(s, n + 1, A2C_READ, pc);
    return n;
}

void bzero(void *p0, s32 p1)
{
    u32 p = A2C_ADDR(p0);
    if (p == 0 || p1 <= 0)
        return;
    a2cCheckRange(p, (u32)p1, A2C_WRITE, PC_BZERO);
    for (s32 i = 0; i < p1; i++)
        A2C_MEM(u8, p, i) = 0;
}

void *memcpy(void *p0, const void *p1, s32 p2)
{
    u32 dst = A2C_ADDR(p0), src = A2C_ADDR(p1);
    if (dst == 0)
        return 0;
    if (p2 > 0) {
        a2cCheckRange(src, (u32)p2, A2C_READ, PC_MEMCPY);
        a2cCheckRange(dst, (u32)p2, A2C_WRITE, PC_MEMCPY);
        for (s32 i = 0; i < p2; i++)
            A2C_MEM(u8, dst, i) = A2C_MEM(u8, src, i);
    }
    return p0;
}

/* A forward copy (dst below src) returns dst + n, as the PS1's does. */
void *memmove(void *p0, const void *p1, s32 p2)
{
    u32 dst = A2C_ADDR(p0), src = A2C_ADDR(p1);
    if (p2 <= 0)
        return p0;
    a2cCheckRange(src, (u32)p2, A2C_READ, PC_MEMMOVE);
    a2cCheckRange(dst, (u32)p2, A2C_WRITE, PC_MEMMOVE);
    if (dst < src) {
        for (s32 i = 0; i < p2; i++)
            A2C_MEM(u8, dst, i) = A2C_MEM(u8, src, i);
        return (void *)A2C_PTR(dst + (u32)p2);
    }
    for (s32 i = p2 - 1; i >= 0; i--)
        A2C_MEM(u8, dst, i) = A2C_MEM(u8, src, i);
    return p0;
}

void *memset(void *p0, s32 p1, s32 p2)
{
    u32 p = A2C_ADDR(p0);
    if (p == 0 || p2 <= 0)
        return 0;
    a2cCheckRange(p, (u32)p2, A2C_WRITE, PC_MEMSET);
    for (s32 i = 0; i < p2; i++)
        A2C_MEM(u8, p, i) = (u8)p1;
    return p0;
}

/* No copy and 0 when both strings end at the same byte. */
char *strcat(char *p0, const char *p1)
{
    u32 dst = A2C_ADDR(p0), src = A2C_ADDR(p1);
    if (dst == 0 || src == 0)
        return 0;
    u32 dstLength = getCheckedLength(dst, PC_STRCAT), srcLength = getCheckedLength(src, PC_STRCAT);
    if (dst + dstLength == src + srcLength)
        return 0;
    a2cCheckRange(dst + dstLength, srcLength + 1, A2C_WRITE, PC_STRCAT);
    for (u32 i = 0; i <= srcLength; i++)
        A2C_MEM(u8, dst, dstLength + i) = A2C_MEM(u8, src, i);
    return p0;
}

char *strcpy(char *p0, const char *p1)
{
    u32 dst = A2C_ADDR(p0), src = A2C_ADDR(p1);
    if (dst == 0 || src == 0)
        return 0;
    u32 length = getCheckedLength(src, PC_STRCPY);
    a2cCheckRange(dst, length + 1, A2C_WRITE, PC_STRCPY);
    for (u32 i = 0; i <= length; i++)
        A2C_MEM(u8, dst, i) = A2C_MEM(u8, src, i);
    return p0;
}

/* Copies at most n + 1 bytes and writes 0 over the last when the source is longer than n. */
char *strncat(char *p0, const char *p1, s32 p2)
{
    u32 dst = A2C_ADDR(p0), src = A2C_ADDR(p1);
    if (dst == 0 || src == 0)
        return 0;
    u32 end = dst + getCheckedLength(dst, PC_STRNCAT);
    u32 srcLength = getCheckedLength(src, PC_STRNCAT);
    u32 count = p2 < 0 ? 1 : srcLength < (u32)p2 + 1 ? srcLength + 1 : (u32)p2 + 1;
    a2cCheckRange(end, count, A2C_WRITE, PC_STRNCAT);
    for (u32 i = 0; i < count; i++)
        A2C_MEM(u8, end, i) = A2C_MEM(u8, src, i);
    if (count <= srcLength)
        A2C_MEM(u8, end, count - 1) = 0;
    return p0;
}

/* Writes exactly n bytes: the string, then zeros. */
char *strncpy(char *p0, const char *p1, s32 p2)
{
    u32 dst = A2C_ADDR(p0), src = A2C_ADDR(p1);
    if (dst == 0 || src == 0)
        return 0;
    if (p2 <= 0)
        return p0;
    a2cCheckRange(src, 1, A2C_READ, PC_STRNCPY);
    a2cCheckRange(dst, (u32)p2, A2C_WRITE, PC_STRNCPY);
    s32 i = 0;
    for (; i < p2; i++) {
        u8 c = A2C_MEM(u8, src, i);
        A2C_MEM(u8, dst, i) = c;
        if (c == 0)
            break;
    }
    for (i++; i < p2; i++)
        A2C_MEM(u8, dst, i) = 0;
    return p0;
}
