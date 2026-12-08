/* Game functions and globals the driver uses, by address from the generated header. */
#ifndef GAME_H
#define GAME_H

#include "smt1_addrs.h"

#ifndef __ASSEMBLER__
#include "types.h"

#define GAME_FN(name, ret, args) ((ret(*) args)ADDR_##name)

/* VSync(-1) returns the vblank count since boot; VSync(n) waits. */
#define gameVSync GAME_FN(VSync, s32, (s32))
/* Reads the BIOS pad buffer into the per-port pad state. */
#define gameUpdatePad GAME_FN(padUpdate, void, (void))
/* Records overlay `id` (DATA.BIN entry 0-7) as loaded in slot `slot`. */
#define gameSetOverlaySlot GAME_FN(SetOverlaySlot, s32, (s32, s32))

/* Task list entry (tskCreate makes one, tskKill kills it). */
typedef struct {
	u32 func;      /* 0x00 update function; the title task's is ADDR_ttlUpdateTask */
	u32 unk04;
	u32 sleepFunc; /* 0x08 runs instead of func while the task sleeps (tskSleep, tskWake); field modes use it */
	u8 unk0C[8];
	u32 next;      /* 0x14 the next task; TASK_LIST_END in the list's last entry, which runs no function */
	u8 unk18[0x14];
	u16 status;    /* 0x2C 1 while a menu task accepts a result */
	u8 unk2E[6];
	u8 *work;      /* 0x34 */
	u8 unk38[4];
	s16 visible;   /* 0x3C */
} gameTask_t;

/* The first task of the list tskRunAll runs: tskRootPtr points at the word holding it. */
#define TASK_LIST (**(gameTask_t *volatile *volatile *)ADDR_tskRootPtr)
#define TASK_LIST_END 0xFFFFFFFFu

/* Map location as the event map-change command and the title's continue pass it to sceneRequest. */
typedef struct {
	s32 unk00;
	s32 kind;      /* 0x04 the title's continue reads the scene kind from here */
	s32 x;         /* 0x08 */
	s32 y;         /* 0x0C */
	s32 dir;       /* 0x10 0-7, N NE E SE S SW W NW */
	s32 map;       /* 0x14 the area id the warp tables give (scnSetCurrentMap) */
	s32 entry;     /* 0x18 gameDngEntry_t, dungeons: what runs on arrival (dngBeginMap, dngEnterProc) */
	s32 unk1C;
	s32 unk20;
} gameLocation_t;

/* Dungeon arrival (dngEnterProc switch on the location's entry). */
typedef enum {
	DNG_ENTRY_WALK = 0,  /* dngMainProc: warps, pits, exits, lifts and the 2D map's entrances */
	DNG_ENTRY_EVENT = 1, /* dngSleepEventProc until the running event ends */
	DNG_ENTRY_LIFT = 2,  /* dngLiftStartProc: inside the lift (dngHandleCell cell 12) */
	DNG_ENTRY_SCRIPT = 6, /* event map change: the step event at the arrival square, else dngSleepMessengerProc */
} gameDngEntry_t;

/* Scene kinds (scnState bytes; the MAP CHANGE debug print names them). */
typedef enum {
	SCENE_MAP2D = 0,
	SCENE_DUNGEON = 1,
	SCENE_DREAM1 = 2,
	SCENE_DREAM2 = 3,
	SCENE_DREAM3 = 4,
	SCENE_NONE = 0xff,
} gameSceneKind_t;

/* scnRequest: requests scene `kind` at `location` (copied; NULL for dreams). The boot task's scnDispatch
   starts it on the next frame. */
#define gameRequestScene GAME_FN(scnRequest, void *, (s32, const gameLocation_t *))
/* evtStart: starts event INDEX of event file FILE (DATA.BIN entry FILE + 48) on the event work. */
#define gameStartEvent GAME_FN(evtStart, void, (s32, s32, s32))
/* evtStop: ends the running event and frees its script, as the title and game over do. */
#define gameStopEvent GAME_FN(evtStop, s32, (void))
/* msgResetTalk: clears the talk step; the game calls it after each evtStop (bootFreeGame, timerExpireProc). */
#define gameResetTalk GAME_FN(msgResetTalk, void, (void))
/* fileIsAllDone: 1 once no file request (overlay, data file) is pending. */
#define gameIsFileIdle GAME_FN(fileIsAllDone, s32, (void))
/* savCreate: the save/load screen task; MODE 1 saves. savIsDone: true once its work has finished. */
#define gameCreateSave GAME_FN(savCreate, gameTask_t *, (u16, u32, u32))
/* 1 when the 2D map / dungeon would open a menu on a pad press: faded in, not moving, no event pending. */
#define gameIsMapIdle GAME_FN(m2dIsIdle, s32, (void))
#define gameIsDungeonIdle GAME_FN(dngCanOpenMenu, s32, (void))
#define gameIsSaveDone GAME_FN(savIsDone, s32, (u8 *))
/* DAChrExistCntGet: party members present (hero and partners, 0-4). */
#define gameCountParty GAME_FN(DAChrExistCntGet, s32, (void))

/* bootReturnToTitle: the game's quit to title (game over, the menu's end game). Its task fades out, ends the scene
   and the event, frees the game state and sets the boot task to load the title again (bootLoadTitle(1)). The
   argument is a function run after the fade until it returns 0 (game over text), or NULL. */
#define gameReturnToTitle GAME_FN(bootReturnToTitle, gameTask_t *, (s32 (*)(void)))
/* tskKill: kills a task (its work is freed). */
#define gameKillTask GAME_FN(tskKill, void, (gameTask_t *))
#define BOOT_TASK (*(gameTask_t *volatile *)ADDR_bootTask)
#define EVENT_WORK (*(u8 *volatile *)ADDR_evtWork)
#define EVENT_WORK_FILE 0x00 /* s16 event file (DATA.BIN entry - 48) */
#define EVENT_WORK_ARGS 0x60 /* s32[8] command arguments */
/* evtCmdLoadOverlay: event command 74 on the event work: RequestDataBinFile of overlay args[0], plus the data files
   overlays 4-6 use; the work's load handle, which the overlay commands wait on, records them. */
#define gameLoadEventOverlay GAME_FN(evtCmdLoadOverlay, s32, (u8 *))
#define SCENE_TASK (*(gameTask_t *volatile *)ADDR_scnTask)
#define SCENE_STATE ((volatile u8 *)ADDR_scnState)
#define SCENE_LOCATION ((volatile gameLocation_t *)ADDR_scnLocation)

/* Scene state bytes. */
#define SCENE_PENDING 0   /* 1 while a request waits for scnDispatch */
#define SCENE_CURRENT 1   /* set from SCENE_REQUESTED once the scene has loaded */
#define SCENE_REQUESTED 2
/* Scene task work byte: nonzero once the scene has loaded. */
#define SCENE_WORK_LOADED 18

/* Boot task work (bootUpdate). */
#define BOOT_TITLE_TASK 4 /* u32 the title task while BOOT_STATE is BOOT_TITLE */
#define BOOT_STATE 9      /* u8 */
typedef enum {
	BOOT_LOAD = 0,
	BOOT_ENTRY = 1,
	BOOT_TITLE = 2,
	BOOT_GAME = 3, /* runs the event work and the scene dispatcher each frame */
} gameBootState_t;

/* Title task work (ttlUpdateTask, overlay 7). */
#define TITLE_MENU_TASK 4 /* u32 the title menu task in TITLE_MENU */
#define TITLE_STATE 79    /* u8 */
#define TITLE_ATTRACT_FIRST 4    /* states 4-0x34 run the attract text; START jumps to TITLE_SKIP */
#define TITLE_ATTRACT_LAST 0x34
#define TITLE_SKIP 0x35
#define TITLE_MENU 0x3E   /* waits for the menu result */
#define TITLE_SAVE_TASK 0x8E0 /* u32 inner menu work: the save screen task of LOAD GAME and CONTINUE */
#define TITLE_CURSOR 0x8DC    /* s16 inner menu work: the menu row */
typedef enum {
	TITLE_ROW_LOAD = 1,     /* LOAD GAME: the card's file list */
	TITLE_ROW_CONTINUE = 2, /* CONTINUE: the suspend file */
} gameTitleRow_t;
/* Save screen work (savWork_t) and its card task's work (savCardWork_t). */
#define SAVE_CARD_TASK 0x8B8   /* u32 the card task */
#define SAVE_PROMPT_TASK 0x17C /* u32 the yes/no window task (winYesNoOpen), NULL without one */
#define SAVE_MSG_BOX_TASK 0x2FC /* u32 the message box task */
#define SAVE_MODE 0x8C6        /* u16 savCreate's mode: 1 save, 2 suspend (QUIT), 3 load, 4 suspend load (CONTINUE) */
#define SAVE_STEP 0x8C8        /* s16 */
#define SAVE_MSG_ID 0x8D0      /* u16 the message text id */
#define SAVE_NEXT_PROMPT 0x8D2 /* s16 the input savTask reads: 0 the file list, 1 the yes/no window */
#define SAVE_INLINE_MSG 0xE10  /* u32 nonzero when the text runs in the caller's message window (a terminal) */
#define SAVE_PROMPT_LIST 0
#define SAVE_PROMPT_YES_NO 1
#define SAVE_YES_NO_YES 0     /* the yes/no window's rows */
#define SAVE_YES_NO_NO 1
#define MSG_BOX_DONE 0x7900    /* s16 message box work: nonzero once its text is shown and savTask takes input */
#define MSG_BOX_DONE_EN 0x5446 /* the same in the English patch's message work */
#define SAVE_SUB_STEP 0x8CA    /* u16 */
#define SAVE_STEP_SELECT 2     /* load: savLoadSelectFile */
#define SAVE_STEP_SAVE_SELECT 3 /* save: savSaveSelectFile */
#define SAVE_SUB_STEP_LIST 1   /* a prompt (the file list, a yes/no window) waits for a choice */
#define SAVE_CARD_CURSOR 6     /* s16 the list row, 3 the autosave */
#define LOAD_ROWS 4
/* Title menu task: work word 0 is the inner menu task, whose work holds the result. */
#define TITLE_INNER_RESULT 16156 /* s16, -1 until decided */
typedef enum {
	TITLE_CHOICE_LOAD1 = 0, /* continue at scnSaveLocation */
	TITLE_CHOICE_LOAD2 = 1,
	TITLE_CHOICE_NEW = 2,
	TITLE_CHOICE_NEW_EXPERT = 3,
} gameTitleChoice_t;

/* Event work (evtCreateWork, 496 bytes). */
#define EVENT_STATE 132 /* u32 0x80 idle, 8/16 load the script, 32 runs */
#define EVENT_PC 0x88     /* u16 byte offset of the current command in the script code */
#define EVENT_CMD 0x198     /* u16 command opcode - 0x40 (evtExecCmd) */
#define EVENT_CMD_STEP 0x194 /* u32 the command's substate; 1 while a window waits */
#define EVENT_CMD_TASK 0x1B0 /* gameTask_t * the command's window (winYesNoCreate, winMenuCreate, winSelectListUpdate) */
#define EVENT_MODE 0x8C      /* u16 command table: EVENT_MODE_TALK runs evtTalkCmdTable, else evtCmdTable */
#define EVENT_MODE_TALK 999
#define TALK_OP_YESNO 0x5B   /* code_b_yesno: evtCmdYesNo */
#define TALK_OP_SELECT 0x5C  /* code_b_select: a0 + 1 options, jumps to the chosen option's procedure */
#define EVENT_OP_CHOICE 0x49 /* evtCmdChoice: menu of a0 + 1 options */
#define EVENT_OP_YESNO 0x5C  /* evtCmdYesNo: jumps on yes (cursor 0) */
#define EVENT_OP_SHOP 0x59   /* evtCmdOvlMenu1: shopCreate, waits until the shop task ends */
#define EVENT_OP_HEAL 0x6C   /* evtCmdOvlMenu2: healCreate */
#define EVENT_OP_RAG 0x6D    /* evtCmdOvlMenu3: ragCreate */
#define EVENT_OP_TERMINAL 0x6E /* evtCmdOvl3Scene: termCreate, waits at step 3 until the terminal task ends */
#define EVENT_OP_CODE_T 0x5E /* evtCodeTTable[a0] */
/* Fusion: code_t 30 (code_t_1egats, overlay 2) keeps its uniWork_t in the command's task word and runs uniProc. */
#define CODE_T_FUSION 30
#define UNI_STATE 0x1378   /* u8 uniProc: 2 top menu, 4 the picks (uniSelectProc), 5-8 the fusion, 10 leaving */
#define UNI_STATE_TOP 2
#define UNI_STATE_SELECT 4
#define UNI_STATE_FUSE 5
#define UNI_STATE_FUSE_END 8
#define UNI_TOP_MENU 0x00  /* gameTask_t * the top menu (winPair); its work's s16 WIN_PAIR_INDEX is the row */
#define WIN_PAIR_INDEX 0x18C
#define UNI_TOP_LEAVE 2    /* top menu rows 0-3 give modes 2 3 0 1 (uniTopMenuModes); mode 0 leaves */
#define UNI_TOP_COLUMN_ROWS 3 /* rows 0-2 in the left column, 3 (sword) in the right */
#define UNI_SELECT 0x24    /* uniSelectWork_t */
#define SEL_STAT 0x130C    /* gameTask_t * the status window, NULL when closed */
#define SEL_CURSOR 0x1314  /* s16 list row */
#define SEL_NO_RESULT 0x1316 /* u16 rows that give no fusion (bit per row) */
#define SEL_NO_RESULT_ROWS 16
#define SEL_STATE 0x1319   /* u8 0-5 the picks, 6 a status window, 7-11 the result, 12 uniCheckResult, 14 the yes/no,
                              15-17 the fusion, 19-21 back to the last pick (a refused result), 22 leaving */
#define SEL_STATE_CONFIRM 6
#define SEL_STATE_ASK 14   /* uniTalkAskYesNo: cursor 0 yes */
#define SEL_STATE_BACK 19  /* uniCheckResult refused the result: in stock, above the hero's level */
/* uniTalkTask: the cathedral's message task; its work holds the yes/no window task at UNI_TALK_YESNO. */
#define UNI_TALK_TASK (*(gameTask_t *volatile *)ADDR_uniTalkTask)
#define UNI_TALK_YESNO 8
#define SEL_COUNT 0x131A   /* u8 list rows */
/* pUni: the fusion's mode (s32), picks so far (s32) and result demon (s32 at 44). */
#define FUSION_WORK (*(u8 *volatile *)ADDR_pUni)
#define FUSION_MODE 0
#define FUSION_PICKS 4
#define FUSION_RESULT 44
/* Shop (op 59, shopCreate, overlay 4): the event command's task work is the shopWork_t. Steps run by (mode, step):
   mode 0 the top menu, 1 buying, 2 selling (shopStepProcs); the antique dealer's by shopAntiqueStepProcs. */
#define SHOP_MSG_BOX 0x00     /* gameTask_t *, work msgBoxWork_t */
#define SHOP_MSG_BOX_STATE 0x198 /* msgBoxWork_t: u16, SHOP_MSG_BOX_CLOSED once its message is done */
#define SHOP_MSG_BOX_CLOSED 2
#define SHOP_MSG_BOX_TEXT 0x04 /* msgBoxWork_t: gameTask_t *, work msgWork_t */
#define MSG_CURSOR 0x7914      /* msgWork_t: gameTask_t * the arrow, visible while a page waits for a button */
#define MSG_CURSOR_EN 0x5448   /* the same in the English patch's message work (enMsgOpen, its own task function) */
#define SHOP_MENU 0x04        /* gameTask_t * the top menu, work shopMenuWork_t */
#define SHOP_PARTY_LIST 0x08  /* gameTask_t * the member list, work shopPartyListWork_t */
#define SHOP_HOLDER_LIST 0x0C /* gameTask_t * the holders of a sold item, work shopHolderListWork_t */
#define SHOP_LIST 0x1C        /* gameTask_t * the item list, work shopListWork_t */
#define SHOP_YES_NO 0x28      /* gameTask_t * */
#define SHOP_MODE 0x34        /* s16 */
#define SHOP_STEP 0x36        /* s16 */
#define SHOP_STEP_INIT 0x38   /* u16 1 while the step waits for input */
#define SHOP_INPUT_KIND 0x40  /* s16 1 the yes/no, 2 the active menu */
#define SHOP_ID 0x48          /* s32 */
#define SHOP_ITEM 0x50        /* s32 the item bought or sold */
#define SHOP_IS_ANTIQUE 0x5C  /* u32 */
#define SHOP_ACTIVE_MENU 0x60 /* winMenuWork_t * the menu that takes the pad */
#define SHOP_QTY 0x68         /* s32 the quantity box's count */
#define SHOP_MENU_OPTIONS 0x14 /* shopMenuWork_t: u8 * option per row (0 buy, 1 sell, others leave) */
#define SHOP_MENU_COUNT 0x18   /* shopMenuWork_t: s16 */
#define SHOP_LIST_MENU 0x04    /* shopListWork_t: gameTask_t * the list's winMenu */
#define SHOP_LIST_ITEMS 0xD6C  /* shopListWork_t: u8 item per row */
#define SHOP_LIST_COUNT 0xE6E  /* shopListWork_t: s16 */
#define SHOP_PARTY_COUNT 0x3C  /* shopPartyListWork_t: s16 rows (menuTask at 0) */
#define SHOP_HOLDER_ROWS 0x04  /* shopHolderListWork_t: rows of 124 bytes, u32 0 picked (menuTask at 0) */
#define SHOP_HOLDER_ROW_SIZE 124
#define SHOP_HOLDER_COUNT 0x18E /* shopHolderListWork_t: s16 */
#define SHOP_OPTION_BUY 0
#define SHOP_OPTION_SELL 1
#define SHOP_MODE_BUY 1
#define SHOP_MODE_SELL 2
#define SHOP_MODE_TOP 0
#define SHOP_STEP_TOP_MSG 2   /* mode 0: the player has nothing to sell */
#define SHOP_STEP_SELL_MSG 2  /* mode 2: more than the money cap lets the player sell */
#define SHOP_STEP_SELL_LIST 0 /* mode 2 */
#define SHOP_STEP_SELL_QTY 1  /* mode 2 */
/* DAItemNumGet: the carried count of ITEM; equip_item_cnt_get(0, ITEM): how many members wear it. */
#define gameGetItemCount GAME_FN(DAItemNumGet, s32, (s32))
#define gameGetEquipCount GAME_FN(equip_item_cnt_get, s32, (s32, s32))

/* Rag's gem shop (op 6D, ragCreate, overlay 5): the event command's task work is the ragWork_t. Steps run by (mode,
   step): mode 0 the top menu, 1 gems for items, 2 gems for a spirit (ragStepProcs). */
#define RAG_MSG_BOX 0x00     /* gameTask_t *, work msgBoxWork_t */
#define RAG_MENU 0x04        /* gameTask_t * the top menu */
#define RAG_LIST 0x08        /* gameTask_t * the gem list, work ragListWork_t */
#define RAG_YES_NO 0x10      /* gameTask_t * */
#define RAG_MODE 0x18        /* s16 */
#define RAG_STEP 0x1A        /* s16 */
#define RAG_STEP_INIT 0x1C   /* u16 1 while the step waits for input */
#define RAG_INPUT_KIND 0x1E  /* s16 1 the yes/no */
#define RAG_ACTIVE_MENU 0x2C /* winMenuWork_t * the menu that takes the pad */
#define RAG_GEM_COUNT 0x3C   /* s16 gems picked for a spirit */
#define RAG_LIST_LEFT_MENU 0x17C  /* ragListWork_t: gameTask_t * the left column's winMenu (gems 0, 2, ...) */
#define RAG_LIST_RIGHT_MENU 0x184 /* ragListWork_t: gameTask_t * the right column's (gems 1, 3, ...) */
#define RAG_LIST_RIGHT_ACTIVE 0x318 /* ragListWork_t: u32 */
#define RAG_LIST_GEMS 0x3A0  /* ragListWork_t: s32 item per list index, 2 * row + column */
#define RAG_MODE_TOP 0
#define RAG_MODE_ITEM 1
#define RAG_MODE_SPIRIT 2
#define RAG_STEP_TOP_MENU 1  /* mode 0 */
#define RAG_STEP_GEM3 2      /* mode 2: steps 0-2 pick gems 1-3 */
#define RAG_ROW_ITEM 0       /* top menu rows */
#define RAG_ROW_SPIRIT 1
#define RAG_ROW_LEAVE 2
#define RAG_GEM_FIRST 228    /* the 12 gems are items 228-239 */
#define RAG_GEMS 12
#define RAG_SPIRITS 8        /* demons 62-69 */
/* uKohoTbl: per spirit a bit per gem (bit N gem 228 + N), the 3 gems that make it. */
#define RAG_SPIRIT_GEMS ((const u16 *)ADDR_uKohoTbl)

/* Window task work (winYesNoCreate, winMenuCreate). */
#define WINDOW_CURSOR 19 /* s16 index of the selected option */
#define SELECT_CURSOR 300 /* s16 index of the selected option in a winSelectListCreate window */
#define WINDOW_DONE 22   /* s16 nonzero once confirmed */
#define EVENT_IDLE 0x80

/* Field modes: the field scene task runs one at a time from scnModeTable (scnStartMode), with the mode's own task
   in scene work word 0 and the mode's update as the scene task's sleep function while it runs. */
#define SCENE_WORK_MODE_TASK 0 /* u32 the task the mode's init returned */
#define SCENE_WORK_MODE 16     /* u8 */
typedef enum {
	FIELD_MODE_EVENT = 0,
	FIELD_MODE_BATTLE = 1,  /* random encounter: overlay 0, BtStartEncount, then scnUpdateModeBattle */
	FIELD_MODE_SYSMENU = 4, /* START: bootUpdateSysMenu */
	FIELD_MODE_NONE = 0xff, /* the field runs (scnUpdateMap2D, scnUpdateDungeon) */
} gameFieldMode_t;
#define FIELD_UPDATE_BATTLE ADDR_scnUpdateModeBattle
/* Encounter task (BtUpdateDungeonEncount, BtUpdateMapEncount): work word 0 is the battle main task. */
#define ENCOUNT_MAIN_TASK 0
/* Battle main task work (overlay 0, BattleMain_Start and the state functions it sets). */
#define BTL_STATE 0x1000    /* s16 7 command input, 13 BattleEndCheck */
#define BTL_STATE_COMMAND 7
/* winMenuWork_t: the row the cursor is on (the port's Retry / Give up window: 0 Retry, 1 Give up). */
#define WIN_MENU_CURSOR 0x26
#define WIN_MENU_ROWS 0x08 /* s16 row count */
/* Use items (176 Ointment to 227 Indulgence). D1ItemParGet ITEM_PAR_EFFECT: the effect, a skill below 128 (SpMagicExe)
   or 128 plus an itemfunc_tbl index (SpItemExe); ITEM_PAR_TARGET: who it is used on. */
#define ITEM_USE_FIRST 176
#define ITEM_USE_LAST 227
#define ITEM_PAR_EFFECT 12
#define ITEM_TARGET_GROUP 0x00 /* an enemy group (BtCmd_PairSel) */
#define ITEM_TARGET_ALLY 0x80  /* a party member: the camp's party list, the battle's slot grid */
#define ITEM_TARGET_CURE 0x82  /* a party member, as ITEM_TARGET_ALLY */
#define ITEM_TARGET_HUMAN 0x83 /* the camp's party list of humans (the incense) */
#define ITEM_EFFECT_DIS_POISON 0x31
#define ITEM_EFFECT_DIS_PARALYZE 0x32
#define ITEM_EFFECT_DIS_STONE 0x33
#define ITEM_EFFECT_HIRANYA 0x83  /* HP and MP */
#define ITEM_EFFECT_SOMA 0x84     /* full HP and MP, cures STATUS_CURABLE */
#define ITEM_EFFECT_KINTAN 0x85   /* revives a DYING member, by a roll */
#define ITEM_EFFECT_REVIVE 0x86   /* revives a DEAD member */
#define ITEM_EFFECT_MAGIC_POT 0x87 /* MP to every member */
/* campCmdMenu: the camp's top menu task, a BtCmdMenuCreate menu (CMD_MENU_CURSOR the tab, CMD_MENU_RESULT); campOpenStep:
   Camp_Proc's step, 0 while the top menu waits. */
#define CAMP_MENU_TASK (*(gameTask_t *volatile *)ADDR_campCmdMenu)
#define CAMP_OPEN_STEP (*(volatile u32 *)ADDR_campOpenStep)
#define CAMP_TAB_ITEM 2
/* campItemWork_t (Camp_Item_Proc's work, overlay 1): its procedure and step, and the list (campList_t) the step shows:
   the menu task, and per row the item, or the member of the party list. */
#define CAMP_ITEM_PROC 0x5C
#define CAMP_ITEM_STEP 0x5E
#define CAMP_ITEM_LIST_MENU 0x60
#define CAMP_ITEM_LIST_IDS (0x60 + 0x4318)
#define CAMP_ITEM_PROC_MENU 5 /* the USE SORT ORDER DROP menu */
#define CAMP_ITEM_PROC_USE 6  /* Camp_Item_Use_Proc */
#define CAMP_ITEM_ROW_USE 0
#define CAMP_USE_STEP_LIST 3  /* the item list */
#define CAMP_USE_STEP_PARTY 5 /* the party list (statOpenPartyList) */
#define CAMP_USE_STEP_CLOSE 8 /* the list left, or the message that no member can use an item or none is carried */
#define RETRY_CHOICE_RETRY 0
#define RETRY_CHOICE_GIVE_UP 1
/* The system menu (START on the field): field mode 4, a window of rows QUIT LOAD CONFIG. */
#define SYSMENU_ROW_LOAD 1   /* bootSysMenuRestart: the LOAD screen (savCreate 3), then the saved location */
#define SYSMENU_ROW_CONFIG 2
/* The CONFIG task (cfgProc) work: the cursor row (s16) and the row values (u16 each, from the message speed row). */
#define CFG_CURSOR_ROW 0x818
#define CFG_VALUES 0x81A
#define SYSMENU_WORK_WINDOW 0 /* the mode task's work word 0: the window task */
#define BTL_STATE_MEMBER 8  /* BattleCommand: each member's command menu */
#define BTL_STATE_TALK 10   /* BattleTalk; its step BTL_STEP_TALK_RUN runs BtTalkRun until the talk script ends */
#define BTL_STEP_TALK_RUN 4
#define BTL_STEP 0x1002     /* s16 step within the state; BattleCommand 1 while the menu waits */
#define BTL_STEP_MENU 1
#define BTL_STEP_CMD 2 /* BattleCommandMenu_Init runs the chosen command */
#define BTL_START_MENU 0x44 /* task: FIGHT TALK ESCAPE AUTO (BtCmdMenuCreate) */
#define BTL_MEMBER_MENU 0x48 /* task: the member's command menu */
/* Battle command menu task work (BtCmdMenuInput: left and up move the cursor back, right and down on, wrapping). */
#define CMD_MENU_CURSOR 0x658 /* s16 */
#define CMD_FIGHT 0  /* start menu entry */
#define CMD_AUTO 3   /* start menu entry: BtAutoProc, the party fights by itself */
#define CMD_TALK 1   /* start menu entry: BattleTalk (state BTL_STATE_TALK) */
#define CMD_DEFEND 4 /* member menu entry, the same in the hero's, a partner's and a demon's menu */
#define CMD_ESCAPE 2 /* start menu entry */
#define CMD_SWORD 0  /* the hero's member menu: SWORD GUN COMP ITEM DEFEND */
#define CMD_MEMBER_ATTACK 0 /* a partner's GUN, a demon's ATTACK */
#define CMD_MENU_COUNT 0x65A /* s16 rows */
#define BTL_MENU_ROWS 5 /* a member menu's rows */
#define BTL_CHR_POS 0x1024   /* u16 the member whose menu is open, 0 the hero */
/* Member commands (DAChrCmdSet). BtCmdListGetId(chr, row) gives a member menu row's: the hero SWORD GUN COMP ITEM
   DEFEND, a partner SWORD GUN MAGIC ITEM DEFEND, a demon ATTACK EXTRA MAGIC RETURN DEFEND. */
typedef enum {
	BTL_CMD_SWORD = 4,
	BTL_CMD_GUN = 5,
	BTL_CMD_COMP = 6,
	BTL_CMD_MAGIC = 7,
	BTL_CMD_ITEM = 8,
	BTL_CMD_DEFEND = 9,
	BTL_CMD_ATTACK = 10,
	BTL_CMD_EXTRA = 11, /* a demon's skills 64-105 (BtMagicListMake list 2) */
	BTL_CMD_RETURN = 12,
} gameBattleCmd_t;
#define gameGetMenuCmd GAME_FN(BtCmdListGetId, s16, (s16, s16))
/* D1BSubCmdExecChk(chr, cmd, &message): zero when the member cannot take the command (no gun, no skill, no MP). */
#define gameCheckCmd GAME_FN(D1BSubCmdExecChk, s32, (s32, s32, s32 *))
/* BattleCommandMenu_Init runs the chosen command. Its step: the magic and EXTRA lists wait at BTL_CMD_STEP_LIST
   (the list window in BTL_MEMBER_MENU, the row's skill at BTL_LIST_IDS), COMP at BTL_CMD_STEP_COMP with its
   SUMMON (ANALYZE) CONFIG menu in BTL_COMP_MENU (BtCmdMenuCreate work), then SUMMON at BTL_CMD_STEP_SUMMON. */
#define BTL_CMD_STEP 0x1004
#define BTL_CMD_STEP_LIST 2
#define BTL_CMD_STEP_COMP 1
#define BTL_CMD_STEP_SUMMON 2
#define BTL_COMP_MENU 0x4C
#define BTL_LIST_IDS 0xDBC /* u8 per list row: the skill, or the summon list's stock demon (chr) */
/* BtCmd_PairSel's step: BTL_PAIR_STEP_CURSOR while the group cursor (BtGroupCursorCreate, task BTL_GROUP_CURSOR)
   waits. BtCmd_CompSummon uses the same step: the stock list waits at BTL_SUMMON_STEP_LIST, the party slot grid
   (winGridCursorCreate, task BTL_COMP_MENU) at BTL_SUMMON_STEP_SLOT. */
#define BTL_PAIR_STEP 0x1006
#define BTL_PAIR_STEP_CURSOR 1
#define BTL_SUMMON_STEP_LIST 2
#define BTL_SUMMON_STEP_SLOT 4
#define BTL_GROUP_CURSOR 0x54
#define GROUP_CURSOR_GROUP 0 /* s16; right adds one, left takes one, wrapping over the two groups */
#define BTL_GROUPS 2
#define BTL_GROUP_SIZE 4 /* group G is chr ENEMY_RECORD_FIRST + 4G to + 4G + 3 */
/* winGridCursorCreate work: the column (left, right) and row (up, down) of the party slot grid, 3 by 2. */
#define GRID_CURSOR_COLUMN 6
#define GRID_CURSOR_ROW 8
#define GRID_COLUMNS 3
/* BtCmd_Item: the item list (task BTL_MEMBER_MENU, the row's item at BTL_LIST_IDS) waits at BTL_CMD_STEP_ITEM_LIST, an
   item for an ally then the party slot grid (task BTL_GRID_CURSOR, circle takes the slot at GRID_CURSOR_SLOT) at
   BTL_CMD_STEP_ITEM_GRID. The list shows the battle's copy of the carried items (BTL_ITEMS: item, count pairs, 0xFF
   ends), less those members already chose this round (BtItemListAdd). */
#define BTL_CMD_STEP_ITEM_LIST 2
#define BTL_CMD_STEP_ITEM_GRID 3
#define BTL_GRID_CURSOR 0x50
#define GRID_CURSOR_SLOT 0 /* s16 party slot, row * GRID_COLUMNS + column */
#define BTL_ITEMS 0xE02
#define BTL_ITEM_COUNT 70
#define BTL_ITEMS_END 0xFF
/* DAChrStatusGet: status bits of record CHR (DEAD 0x8000, DYING 0x4000, STONE 0x2000, PALYZE 0x1000, ...);
   BtCondChek skips a member's turn with any of STATUS_DISABLED. */
#define gameGetStatus GAME_FN(DAChrStatusGet, u16, (s32))
#define STATUS_DISABLED 0xF078
#define STATUS_DEAD 0xC000
#define STATUS_DEAD_ONLY 0x8000
#define STATUS_DYING 0x4000
#define STATUS_STONE 0x2000
#define STATUS_PARALYZE 0x1000
#define STATUS_POISON 0x0800
#define gameSetStatus GAME_FN(DAChrStatusSet, s32, (s32, s16))
#define gameSetHp GAME_FN(DAChrHpSet, s32, (s32, s16))
#define gameSetMp GAME_FN(DAChrMpSet, s32, (s32, s16))
#define gameGetHpMax GAME_FN(DAChrHpMaxGet, s32, (s32))
/* Swaps a dead, dying or stone member in the front row with the live member behind (the game runs it after each
   battle action and in the camp). */
#define gameUpdatePartyOrder GAME_FN(DAPartyUpdateOrder, s32, (void))
/* The COMP menu's SUMMON row (btCompMenuIds and the short list both start with it). */
#define COMP_MENU_SUMMON_ROW 0
#define CMD_MENU_RESULT 0x64A /* s16 BtCmdMenuCreate work: -1 while it waits */
/* msgWin: the message window. Mode 1 and 3 wait for a button after the text; draw state 1 once the text is whole. */
#define MSG_WIN_MODE (*(volatile s16 *)ADDR_msgWinMode)
#define MSG_WIN_DRAW_STATE (*(volatile s16 *)ADDR_msgWinDrawState)
#define MSG_WIN_MODE_WAIT 1
#define MSG_WIN_MODE_WAIT_LAST 3
#define MSG_WIN_DRAWN 1
/* msgTalkRunStep: the step of the one msgRunTalk every talk shares; 0 when no talk runs. */
#define MSG_TALK_STEP (*(volatile u8 *)ADDR_msgTalkRunStep)
/* BtResult (overlay 0): 1 back to the field, 2 party lost, 3 enemies gone (BattleAttack). */
#define BATTLE_RESULT (*(volatile s16 *)ADDR_BtResult)
#define BATTLE_RESULT_LOST 2
/* BtMainTask: the battle main task (BattleMain_Start); BtEncountState 2 while it runs (BtUpdateTask, the
   encounter tasks); both in overlay 0, valid only while it is loaded. */
#define BATTLE_MAIN_TASK (*(gameTask_t *volatile *)ADDR_BtMainTask)
#define BATTLE_ENCOUNT_STATE (*(volatile s16 *)ADDR_BtEncountState)
#define BATTLE_ENCOUNT_RUN 2
#define OVERLAY_BATTLE 0
#define OVERLAY_SHOP 4   /* shop and heal; op 74 also loads a data file for overlays 4-6 */
/* D1BufDevGet: enemy demon of event battle group N (event op 4F sets group 0). */
#define gameGetEnemyDemon GAME_FN(D1BufDevGet, s32, (s32))
/* evtIsActive: nonzero while an event runs. */
#define gameIsEventActive GAME_FN(evtIsActive, s32, (void))
/* movReadPads: pad bits during movie playback (movPlay); START (MOVIE_PAD_START) ends a movie played with flag 1. */
#define gameReadMoviePads GAME_FN(movReadPads, u32, (void))
#define MOVIE_PAD_START 0x800
/* D1RandGet: rand() & 0xFF; evtCmdIfRand jumps when its a0 >= the roll (hookEventRand replaces that call). */
#define gameRand GAME_FN(D1RandGet, s32, (void))
/* D1EncEnmGet: entry (roll & 15) of encounter row ROW in enmcode_tbl (16 demon bytes per row) is the enemy; BattleOpen
   passes the row in the battle work. DATypeAtrGet(type, attr): a demon's rate for an attack attribute (8 normal, 0 no
   effect, 13 and up handled apart by DAChrAtrAdjRateGet); D1DevParAtrTypeGet: the demon's attribute type. */
#define ENCOUNT_ROW_ENTRIES 16
#define ENCOUNT_ROWS ((const u8 *)ADDR_enmcode_tbl)
#define BTL_ENCOUNT_ROW 0x1008 /* s32 */
#define gameGetDemonAtrType GAME_FN(D1DevParAtrTypeGet, s32, (s32))
#define gameGetAtrRate GAME_FN(DATypeAtrGet, s32, (s32, s32))
#define ATR_GUN 1
/* Attack choice: DAChrAtrAdjRateGet(chr, attr) is a member's rate for an attack attribute (15 absorbs), D1BSubDmgAtrAdj
   applies it to a damage value. The damage code's inputs: DAChrAtkGet(chr, 0 sword or demon attack, 1 gun),
   DAChrDefGet, DAChrMAtkGet; a weapon's attribute is its item parameter ITEM_PAR_ATR (D1ItemParGet). Skills: attribute,
   power (0 for spells that do no damage), MP cost, target count (D1MgcCntGet, SKILL_COUNT_ALLY* for the party). */
#define gameGetAtrAdjRate GAME_FN(DAChrAtrAdjRateGet, s32, (s32, s32))
#define gameApplyAtrRate GAME_FN(D1BSubDmgAtrAdj, s32, (s32, s32))
#define ATR_RATE_ABSORB 15
#define gameGetAttack GAME_FN(DAChrAtkGet, s32, (s32, s32))
#define ATTACK_SWORD 0
#define ATTACK_GUN 1
#define gameGetDefense GAME_FN(DAChrDefGet, s32, (s32))
#define gameGetMagicAttack GAME_FN(DAChrMAtkGet, s32, (s32))
#define gameIsAlive GAME_FN(DAChrExistLiveChk, s32, (s32))
#define gameGetEquip GAME_FN(DAChrEquipGet, s32, (s32, s32))
#define gameGetItemParam GAME_FN(D1ItemParGet, void, (s32, s32, u8 *))
#define ITEM_PAR_ATR 7
#define ITEM_PAR_TARGET 13
#define EQUIP_SWORD 0
#define EQUIP_BULLETS 6
#define gameGetSkillAtr GAME_FN(D1MgcTypeGet, s32, (s32))
#define gameGetSkillPower GAME_FN(D1MgcPowerGet, s32, (s32))
#define gameGetSkillCount GAME_FN(D1MgcCntGet, s32, (s32))
#define gameGetSkillCost GAME_FN(D1MgcConsunmeGet, s32, (s32))
#define gameGetMp GAME_FN(DAChrMpGet, s32, (s32))
#define SKILL_COUNT_ALLY 0x80
#define SKILL_COUNT_ALLIES 0x82
#define SKILL_PHYSICAL 87 /* skills from here hit as the member's attack (D1BSubMgcDmgMake) */
/* BtAtkSpMagic_tbl: 6 bytes per skill; BtMagicListMake lists a skill whose first byte has SKILL_IN_BATTLE, below
   SKILL_EXTRA_FIRST in MAGIC and from there below SKILL_EXTRA_END in EXTRA. A demon has CHR_DEMON_SKILLS slots at
   CHR_SKILLS (0xFF empty); a human's learned list is there after D1ChrMgcBufSet, D1ChrMgcLeanNumGet long. */
#define SKILL_TABLE ((const u8 *)ADDR_BtAtkSpMagic_tbl)
#define SKILL_TABLE_SIZE 6
#define SKILL_IN_BATTLE 0x40
#define SKILL_EXTRA_FIRST 64
#define SKILL_EXTRA_END 106
#define SKILL_NONE 0xFF
#define CHR_SKILLS 103
#define CHR_DEMON_FIRST 4 /* chr 0 the hero, 1-3 partners, 4-15 demons */
#define CHR_DEMON_SKILLS 3
#define CHR_STOCK_END 16
#define gameSetSkillList GAME_FN(D1ChrMgcBufSet, s32, (s32))
/* COMP SUMMON lists a stock demon (chr 4-15) that exists, lives and is not in the party; it summons into an empty
   party slot (D1PartyOrderGet -1) for level * SUMMON_MACCA_PER_LEVEL macca when the alignments match. */
#define gameExists GAME_FN(DAChrExistChk, s32, (s32))
#define gameIsDead GAME_FN(DAChrDeadChk, s32, (s32))
#define gameIsInParty GAME_FN(DAChrPartyInChk, s32, (s32))
#define gameCheckAlign GAME_FN(DAChrAlignMatchChk, s32, (s32, s32))
#define PARTY_ORDER 0xBF0 /* pty_ptr: s16 per party slot, its record or -1 (D1PartyOrderGet, a battle overlay function) */
#define PARTY_SLOTS 6
#define SUMMON_MACCA_PER_LEVEL 32
/* DAPartySlotMaxGet: the demons the party may hold (3, 4 with event bit 0xF0); BtCmd_CompSummon refuses a summon
   when the party's demons, dead ones too, reach it. */
#define gameGetPartyDemonMax GAME_FN(DAPartySlotMaxGet, s32, (void))
#define gameCountSkills GAME_FN(D1ChrMgcLeanNumGet, s32, (s32))
/* btAtkWork: the attack being applied, words attacker and target chr. */
#define ATTACK_WORK ((const volatile s32 *)ADDR_btAtkWork)
#define ATTACK_WORK_ATTACKER 0
#define ATR_RATE_NONE 0
#define ATR_RATE_SPECIAL 13
/* D1DevActGet (overlay 0): an enemy demon's action roll, 0 attack, N its skill N - 1 (BtAtkEemyAct). */
#define gameGetDemonAct GAME_FN(D1DevActGet, s32, (s32))
/* evtStartScript(work, file, proc, mode, hud): starts event file FILE at procedure PROC on WORK; mode 999 runs it with
   the talk command table (BtTalkRun starts 40:0 so, hookTalkStart replaces that call). */
#define gameStartScript GAME_FN(evtStartScript, void, (u8 *, s32, s16, s32, s32))
/* D1BSubTalkCodeSet, D1BSubTalkTypeSet (overlay 0): the talk code (BtTalkLoad sets the demon's, code_b_zoku adds 0x50)
   and the talk type (code_b_saki's argument). */
#define gameSetTalkCode GAME_FN(D1BSubTalkCodeSet, void, (s16))
#define gameSetTalkType GAME_FN(D1BSubTalkTypeSet, void, (s16))
/* dngCheckMove(cmd, dngWork): what blocks the dungeon move CMD, DNG_MOVE_WALL for a wall (dngMove bumps into it;
   2 and 3 are doors, which open). */
#define gameCheckMove GAME_FN(dngCheckMove, s32, (s16, u8 *))
#define DNG_WORK (*(u8 *volatile *)ADDR_dngWork)
#define DNG_MOVE_FORWARD 1
#define DNG_MOVE_BACK 3
#define DNG_MOVE_WALL 1
/* dngGetCell(pos, dngWork): the kind of square POS (dngPos_t) is; dngBuildView(dir / 1024, dngWork) rebuilds the
   visible squares after a position change. */
#define gameGetCell GAME_FN(dngGetCell, s32, (s16 *, u8 *))
#define gameBuildView GAME_FN(dngBuildView, s32, (s32, u8 *))
/* dngHandleCell: entering a link square changes the map, a warp pad asks to warp. The low 7 bits are the kind. */
#define DNG_CELL_KIND 0x7F
#define DNG_CELL_LINK 7
#define DNG_CELL_WARP 8
#define DNG_CELL_WARP_ALT 9
#define DNG_CAM_DIR 0x0082      /* s16 camera rotation y, set with the facing */
/* dngWork_t: the player's square and facing (dngPos_t pos: s16 x, y, z, dir; dir 0-4095, 1024 a quarter turn) and the
   move dngUpdate animates towards dest. dngReadInput takes the pad when pos equals dest and no bump or door runs. */
#define DNG_TASK 0x0000         /* gameTask_t *; its function is ADDR_dngMainProc while the pad moves the player */
#define DNG_DEST 0x5B78         /* dngPos_t */
#define DNG_POS 0x5B80          /* dngPos_t */
#define DNG_POS_X 0
#define DNG_POS_Z 4
#define DNG_POS_DIR 6
#define DNG_MOVE_STATE 0x5BA6   /* s16 0, or a door or darkness step in progress */
#define DNG_SLIDE_KIND 0x5BA8   /* s16 0, or the bump against a wall in progress */
#define DNG_MOON_STEPS 0x5BBC   /* u32 counted by MoonCountUp3D after each step's encounter check */
/* A step event (dngHandleStepCell): dngEventStartProc starts file and procedure, then dngSleepEventProc holds the
   field until the event ends and returns to the saved function. */
#define DNG_EVENT_RETURN 0x5BC8 /* u32 the task function to return to */
#define DNG_EVENT_BUSY 0x5BB2   /* s16 dngEventStartProc starts the event only while 0 */
#define DNG_EVENT_FILE 0x5BE4   /* u32 */
#define DNG_EVENT_PROC 0x5BEC   /* u32 */
/* m2dWork_t: the 2D map. A step scrolls 8 frames (4 while Cross is held), then m2dUpdateStep moves the square. */
#define M2D_WORK (*(u8 *volatile *)ADDR_m2dWork)
#define M2D_TASK 0x0000         /* gameTask_t *; its function is ADDR_FieldMapProc while the pad moves the player */
#define M2D_STEP_COUNT 0x002C   /* u32 steps (m2dUpdateStep, before the encounter check) */
#define M2D_ABS_X 0x84DC        /* s16 square */
#define M2D_ABS_Y 0x84DE
#define M2D_DIR 0x84E0          /* s16 last pad direction */
#define M2D_SCROLL_COUNT 0x84E6 /* s16 frames left in the step's scroll, -1 when none runs */
/* Runs the event command at the work's pc (hookEventCmd replaces evtRunScript's call). */
#define gameExecEventCmd GAME_FN(evtExecCmd, s32, (u8 *))
/* rand(): RAND_SEED = RAND_SEED * RAND_MUL + RAND_ADD, returns bits 16-30 of it; D1RandGet keeps the low byte. */
#define RAND_SEED (*(volatile u32 *)ADDR__rand_seed)
#define RAND_MUL 0x41C64E6Du
#define RAND_MUL_INVERSE 0xEEB9EB65u /* RAND_MUL * RAND_MUL_INVERSE == 1 mod 2^32 */
#define RAND_ADD 0x3039u
/* evtReadArgs: after the opcode byte the argument count, then per 4 arguments a u16 of 4-bit kinds; an argument is
   a s16 (kind 0xC), a u32 (0xD), 1 (0xB), 0 (0xE), else event register KIND of the work. */
#define EVENT_CODE 0x0C   /* u8 * script code */
#define EVENT_REGS 0x20   /* s32[11] registers */
#define ARG_KIND_S16 0xC
#define ARG_KIND_U32 0xD
#define ARG_KIND_ONE 0xB
#define ARG_KIND_ZERO 0xE
/* Battle talk checks (evtTalkCmdTable) that jump to a1 when they pass, else fall through:
   code_b_qqqq D1RandGet() < code_b_qqqq_tbl[a0]; code_b_lvch the hero's level below the talker's (a0 0, 1), below
   twice it plus 4 (a0 2), its race 0x15 (3), else a human; code_b_intcCall and code_b_mrch the hero's stat 1 or 2
   below the talker's plus D1RandGet() & mask; code_b_luck the hero's luck below D1RandGet() & mask; code_b_ifflag
   event bit a0 set. */
#define TALK_OP_RAND 0x44
#define TALK_OP_LEVEL 0x45
#define TALK_OP_INT 0x46
#define TALK_OP_LUCK 0x47
#define TALK_OP_MAGIC 0x48
#define TALK_OP_IFFLAG 0x62
#define TALK_LEVEL_TWICE 2
#define LEVEL_MAX 99
#define CHR_STAT_STRENGTH 0 /* D1CharParSet: sword attack */
#define CHR_STAT_INT 1
#define CHR_STAT_MAGIC 2
#define CHR_STAT_VITALITY 3
#define CHR_STAT_AGILITY 4 /* D1CharParSet: sword and gun hit */
#define CHR_STAT_LUCK 5
#define CHR_STAT_LIMIT 127 /* a base stat is s8 */
#define gameGetCharParam GAME_FN(DAChrParGet, s32, (s32, s32))
#define gameGetLevel GAME_FN(DAChrLevelGet, s32, (s32))
#define gameGetTalkChr GAME_FN(D1BSubTalkChrIdxGet, s32, (void))
#define gameIsEventBitSet GAME_FN(DAEventBitChk, s32, (u32))
#define ROLL_JUMP 0
#define ROLL_FALL 0xff
/* DAChrAlignSet / DAChrAlignGet: alignment u16 of record CHR; DAChrAlignTypeGet reads its high byte (below 0x70
   type 0, from 0x90 type 2, else 1). */
#define gameSetAlign GAME_FN(DAChrAlignSet, void, (s32, s32))
#define gameGetAlign GAME_FN(DAChrAlignGet, s32, (s32))
/* BtFieldResult: what the field's battle mode polls (scnUpdateModeBattle): 1 field, 2 game over. */
#define BATTLE_FIELD_RESULT (*(volatile s16 *)ADDR_BtFieldResult)

/* Party (pty records, 124 bytes per character: 0 hero, 1-3 partners, 4 and up the COMP stock). */
#define PARTY_SLOTS 6
#define DEMON_MAX 293 /* last entry of the demon table D1CharBufCreateDevil reads */
/* Demon ids (devil_name_tbl) of the party the boss and caller items fill. */
typedef enum {
	DEMON_VISHNU = 0,
	DEMON_INDRA = 1,
	DEMON_FUDOU_MYOUOU = 2,
} gameDemonId_t;
/* code_t_26join: event command 0x26, party join; reads its argument from the event work. */
#define gameJoinParty GAME_FN(code_t_26join, s32, (const s32 *))
#define EVENT_CHOICE_LAST 0x60 /* s32 evtCmdChoice: options - 1 (its (message, procedure) pairs follow) */
#define EVENT_ARG0 0x64 /* s32 first command argument in the event work */
#define JOIN_HERO 0
/* D1StockSpaceSearch: first free COMP stock record (4 and up), -1 when full. */
#define gameFindStockSpace GAME_FN(D1StockSpaceSearch, s32, (void))
/* D1CharBufCreateDevil: creates demon DEMON in record CHR from the demon table (as a talk recruit does). */
#define gameCreateDemon GAME_FN(D1CharBufCreateDevil, s32, (s32, s32))
/* D1CPStockMaxGet: COMP stock records (6 to 12 by the COMP's event bits), from STOCK_FIRST. */
#define gameGetStockMax GAME_FN(D1CPStockMaxGet, s32, (void))
#define STOCK_FIRST 4
/* ExitParty: takes record CHR out of its party slot, if it has one. DAChrExistClr: frees record CHR. */
#define gameLeaveParty GAME_FN(ExitParty, s32, (s32))
#define gameFreeChar GAME_FN(DAChrExistClr, s32, (s32))
/* DAItemNumCal: adds COUNT to the carried number of ITEM (as a treasure gives one). */
#define gameAddItem GAME_FN(DAItemNumCal, s32, (s32, s32))
/* D1CPDevSummon: puts record CHR into party slot SLOT (COMP summon). */
#define gameSummonDemon GAME_FN(D1CPDevSummon, s32, (s32, s32))

/* DAChrEquipSet: sets equipment slot SLOT (0-6) of record CHR to ITEM; D1ChrParSet recomputes its parameters.
   D1ChrEquipInit does both with D1ChrEquipInitTable, the starting equipment of partners 1-3 (7 bytes each). */
#define gameSetEquip GAME_FN(DAChrEquipSet, s32, (s32, s32, s32))
#define gameSetCharParams GAME_FN(D1ChrParSet, s32, (s32))
#define EQUIP_SLOTS 7
/* DAChrLevelSet, DAChrExpSet, DAChrHpMaxRec: level and EXP of record CHR (the EXP a level starts at is
   DABaseExpGet(level); a battle's level up recomputes the level from the EXP); HP up to its maximum. D1ChrParSet
   computes the maximum from the level and the stats (base stats, s8 per stat, plus the equipment's). */
#define gameSetLevel GAME_FN(DAChrLevelSet, s32, (s32, s32))
#define gameSetExp GAME_FN(DAChrExpSet, s32, (s32, u32))
#define gameGetLevelExp GAME_FN(DABaseExpGet, u32, (s32))
#define gameFillHp GAME_FN(DAChrHpMaxRec, s32, (s32))
#define PARTY_RECORDS (*(u8 *volatile *)ADDR_pty_ptr)
#define PARTY_RECORD_SIZE 124
/* Battle rewards: the hero record's EXP (u32 at its start) and the money block after the records (pty_money 0x8010CA70
   minus the records' 0x8010BED0): macca and magnetite, s32 each. */
#define PARTY_HERO_EXP (*(volatile u32 *)(PARTY_RECORDS + JOIN_HERO * PARTY_RECORD_SIZE))
#define PARTY_ITEMS 0xC08        /* 512 bytes of items */
#define PARTY_ITEMS_SIZE 512
#define PARTY_EVENT_BITS 0xE08   /* DAEventBitOn: 32 bytes, after the items */
#define PARTY_EVENT_BITS_SIZE 32
#define PARTY_CHAR_RECORDS 16
#define PARTY_MACCA (*(volatile s32 *)(PARTY_RECORDS + 0xBA0))
#define PARTY_MAG (*(volatile s32 *)(PARTY_RECORDS + 0xBA4))
#define ITEM_ID_COUNT 256 /* item ids DAItemNumCal takes (the catalog's items.tsv) */
/* chrPar_t fields; records 16-23 are the battle's enemies (D1BtlEnmNumGet). */
#define CHR_DEMON 0x10 /* u16 */
#define CHR_HP 0x16    /* s16 */
#define CHR_MP 0x1A    /* s16 */
#define ENEMY_RECORD_FIRST 16
#define ENEMY_RECORDS 8
#define CHR_BASE_STATS 0x30
#define CHR_STAT_COUNT 6
#define EQUIP_INIT_TABLE ((const u8 *)ADDR_D1ChrEquipInitTable)

/* Encounters: event bit 0xFF off allows them; CheckEncount compares 10 * D1RandGet() with the rate. */
#define gameClearEventBit GAME_FN(DAEventBitOff, s32, (u32))
#define gameSetEventBit GAME_FN(DAEventBitOn, s32, (u32))
#define EVENT_BIT_NO_ENCOUNT 0xff
/* The hero has the COMP (event 16:1 sets it); without it D1GSCPUseChk refuses COMP in battle. */
#define EVENT_BIT_COMP 2
/* Get2dBgNo: the 2D map background (map tiles, area entries) is 1 with bit 0x2F, 2 with 0x57 too, 3 with 0x9E too. */
#define EVENT_BIT_BG1 0x2f
#define EVENT_BIT_BG2 0x57
#define EVENT_BIT_BG3 0x9e
#define gameSetEncountRate GAME_FN(DAEncountSet, void, (s32))
#define gameGetEncountRate GAME_FN(DAEncountGet, s32, (void))
#define ENCOUNT_RATE_MAX 2550 /* the cap DAEncountCal keeps */
/* D1EncRollChk(level, attr): expert mode's encounter roll per step (dngCheckEncount), nonzero when
   ((attr + 3) / 4 + 10) * (D1RandGet() & 15) + level >= 255; zone level 0 has no encounters. */
#define gameCheckEncountRoll GAME_FN(D1EncRollChk, s32, (s32, s32))

/* padTestRepeat(port, bit): nonzero on a press or key repeat of button BIT (bit index of PAD_*). */
#define gamePadTestRepeat GAME_FN(padTestRepeat, s32, (s32, s32))
/* Level-up point screen (lvupAllocProc, work of the task running lvupProc): circle adds a point to the stat under the
   cursor, which stops at LVUP_STAT_MAX, so the points left can only go to another stat. */
#define LVUP_CURSOR 0x12 /* s16 0-5 */
#define LVUP_STATS 0x20  /* u8 * per stat */
#define LVUP_STAT_MAX 40
/* BIOS pad buffer, 0x22 bytes per port: status (0 = ok), type << 4 | length, buttons (active low). */
#define PAD_BUFFER ((volatile u8 *)ADDR_padBuffer)
/* padState: 12 bytes per pad; byte 10 is the enable flag padSetEnabled sets (bootReturnToTitle clears pad 0's). */
#define PAD_STATE ((volatile u8 *)ADDR_padState)
#define PAD_STATE_ENABLED 10
#define PAD_TYPE_DIGITAL 0x41

/* Digital pad buttons as the game reads them (active high). */
#define PAD_SELECT 0x0001
#define PAD_START 0x0008
#define PAD_UP 0x0010
#define PAD_RIGHT 0x0020
#define PAD_DOWN 0x0040
#define PAD_LEFT 0x0080
#define PAD_L2 0x0100
#define PAD_R2 0x0200
#define PAD_L1 0x0400
#define PAD_R1 0x0800
#define PAD_TRIANGLE 0x1000
#define PAD_CIRCLE 0x2000
#define PAD_CROSS 0x4000
#define PAD_SQUARE 0x8000
#endif

#endif
