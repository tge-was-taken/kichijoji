/* In-game test driver for PS1 SMT1: runs the lines of script.txt from the first game loop frame and writes one
   result line per item to result.txt (PCdrv). Scene items enter game states through the game's own functions
   (title, scene request, event start, party join and random encounter); see README.md. */
#include "game.h"
#include "driver_io.h"
#include "hooks.h"
#include "catalog_tables.h"

#define SCRIPT_PATH "script.txt"
#define LOG_PATH "result.txt"
#define SCRIPT_MAX 131072 /* a derived soak replay runs thousands of items */
#define LINE_MAX 256
#define TAG_MAX 95
#define ITEM_ARGS_MAX 10
#define WAITOVL_DEFAULT_MAX 3000
#define BUDGET_DEFAULT 600
#define END_WAIT_MAX 1800
#define END_WAIT_BOSS 3600 /* frames after the last fight ended (slow summoner talk between fights) */
#define BATTLE_END_WAIT_MAX 12000 /* frames a battle item's fight may take to end the battle before the run ends */
#define ENTER_WAIT_MAX 3000 /* frames an entry may take beyond the budget */
#define CALLER_WAIT_MAX 12000 /* frames an event with a caller may run before it reaches the procedure (fights first) */
#define FIGHT_WAIT_MAX 40000 /* frames from the item start in which a procedure with its own battle, or a boss
                                path's fights, may run (a boss fight with the level 99 party takes about 10000) */
#define OVERLAY_COUNT 8
#define BATTLE_PRESS_EVERY 8
#define EVENT_END_WAIT 60 /* frames an ended event menu leaves the event to finish before evtStop */
#define NAM_NAME 0x7B4     /* namWork_t: name buffer, 9 u16 */
#define NAM_NAME_SIZE 18
#define NAM_MSG_TASK 0x7B0 /* namWork_t: the message window in front of the grid */
#define NAM_NAME_LEN 0x7C6
#define NAM_IN_GRID 0x7CA
#define NAM_GRID_COL 0x7E4
#define NAM_HUMAN_ID 0x7E8
#define NAME_SETTLE 32    /* frames after the name entry starts before the first press */
#define OPTIONS_SETTLE 16 /* frames after the last press before the options item ends */
#define SAVE_KIND_SAVE 1         /* savCreate's mode for the save screen */
#define SAVE_KIND_LOAD 3         /* savCreate's mode for the load screen */
#define SAVE_TASK_PRIO 0x900000  /* savCreate's task order, as the port driver passes */
#define HERO_EQUIP_FROM 2 /* partner whose starting equipment the hero gets */
#define PATH_HERO_LEVEL 99 /* hero of a path with battles: the top level and stats, so he lasts the fights it wins */
#define PATH_HERO_STAT LVUP_STAT_MAX
#define BOSS_EVENT_GRACE 30 /* frames a boss event may be idle before the item counts it as ended */
#define SOAK_SCRIPT_MAX 1024 /* the items one soak pick writes */
#define SOAK_DEMON_LAST 246 /* last demon a recruit or fusion gives (243-246: Apostates); enemy humans, machines, bosses follow */
#define RETURN_WAIT 600 /* frames the return item waits for the running field */
#define SOAK_STUCK 9000 /* frames without the field or the title menu before the soak warps out (a menu loop) */
#define QUEUE_MAX 1024 /* queue: the presses queued for the next scene item */
#define WINDOW_SEEN_MAX 32 /* answers, boss: windows answered past the path or the answers text remembered */
#define TALK_FILE_FIRST 32 /* first battle talk event file (32-40); those procedures run in a battle talk */

typedef enum {
	ITEM_NONE,
	ITEM_FRAMES,  /* frames N: budget of the following scene items */
	ITEM_WAIT,    /* wait N: run N game frames */
	ITEM_PRESS,   /* press BUTTONS EVERY: hold BUTTONS one frame every EVERY frames from now on (0 stops) */
	ITEM_HOLD,    /* hold BUTTONS N: hold BUTTONS for N frames */
	ITEM_TAG,     /* tag NAME: start a trace session */
	ITEM_WAITOVL, /* waitovl ID [MAX]: wait until overlay ID loads, at most MAX frames */
	ITEM_PACE,    /* pace on|off: on keeps the game's VSync(2) wait, off (default) skips it */
	ITEM_EXIT,    /* exit: end the run */
	ITEM_MOVIE,
	ITEM_WALK,    /* walk BUTTONS MOVES: on the field, hold BUTTONS until the player has made MOVES moves */
	ITEM_RETRY,   /* retry N: answer the port's Retry / Give up window Retry N times, then Give up */
	ITEM_GIVE,    /* give ITEM COUNT: adds COUNT of ITEM to the carried items */
	ITEM_BIT,     /* bit N: sets event bit N */
	ITEM_ALIGN,   /* align N: sets the hero's alignment to N */
	ITEM_ENEMYACT, /* enemyact N: every enemy's action roll gives N (0 attack, 1-3 its skills), -1 the game's roll */
	ITEM_ENCOUNT, /* encount N: allows encounters (event bit 0xFF off) and sets the encounter count to N */
	ITEM_SAVESTATE, /* savestate [AFTER|movie|card]: the save state hotkey AFTER frames from now (default 0), at the
	                   next movie frame, or once a card command waits for its sync; `- savestate` logs the result
	                   (port only) */
	ITEM_LOADSTATE, /* loadstate [AFTER|movie|card]: the load state hotkey, as savestate */
	ITEM_CLOSE,   /* close: a window close; the first asks whether to quit, one while it asks quits (port only) */
	ITEM_ALTENTER, /* altenter: Alt+Enter, windowed to borderless and back, written to the settings file (port only) */
	ITEM_SETTING, /* setting KEY VALUE: sets a setting as the options screen does, not written (port only) */
	ITEM_LOSEDEVICE, /* losedevice: the GPU device is taken as lost and made again, as after a driver reset (port only) */
	ITEM_SOAK,    /* soak SEED FRAMES: items picked at random from SEED for the state the game is in, for FRAMES frames */
	ITEM_REPLAY,  /* replay FILE: the item lines of FILE, with the soak on as the run that recorded them had it */
	ITEM_RETURN,  /* return: back to the title as the system menu's end game does */
	ITEM_KEYS,    /* keys WORD...: one press per 8 frames, WORD is BUTTONS or BUTTONS*N (N presses) */
	ITEM_QUEUE,   /* queue WORD...: presses as keys, made while the next scene item runs (after the words before) */
	ITEM_ANSWERS, /* answers TEXT: the next event or talk item answers its windows by TEXT ('y', 'n' or a digit each) */
	ITEM_SAVE_ANSWERS, /* saveanswers TEXT: the next save screen answers its prompts (drvGetSaveAnswerButtons) */
	ITEM_FUSION,  /* fusion ROW: the next event item's cathedral takes top menu row ROW, one fusion, then leaves */
	ITEM_RAG,     /* rag: the next event item's Rag trades every gem for its item and every spirit, then leaves */
	ITEM_SHOP,    /* shop [ITEM COUNT]...: the next event item's shop buys each row, sells COUNT of each ITEM, leaves */
	ITEM_PARTY,   /* party [DEMON...]: the hero and DEMONs join an empty party, as the battle item's party */
	ITEM_JOIN,    /* join CHR: partner CHR (1-3) joins the party with his starting equipment */
	ITEM_EQUIP,   /* equip CHR SLOT ITEM: record CHR wears ITEM in equipment slot SLOT (0-6), -1 empties it */
	ITEM_STOCK,   /* stock FIRST LAST: demons FIRST-LAST created in the free COMP stock records */
	ITEM_BAG,     /* bag COUNT: COUNT of every item */
	ITEM_MONEY,   /* money MACCA MAG: sets the macca and magnetite */
	ITEM_LEVEL,   /* level N: the hero at level N with full HP */
	ITEM_LOCATION, /* location KIND MAP X Y [DIR]: scene where event and battle items run */
	ITEM_TITLE,   /* title: the title menu, skipping the attract text */
	ITEM_NEWGAME, /* newgame [CHOICE]: title menu result CHOICE (2 normal, 3 expert) */
	ITEM_FIELD,   /* field KIND MAP X Y [DIR]: scene request at a location */
	ITEM_EVENT,   /* event FILE INDEX: event start */
	ITEM_MAP2D,
	ITEM_MAP3D,
	ITEM_WARP,
	ITEM_ROOMS,   /* rooms MAP: walks every reachable cell of dungeon map MAP, facing each wall, from each arrival */
	ITEM_BOSS,
	ITEM_BATTLE,  /* battle [DEMON...]: party join, then a random encounter on the location field */
	ITEM_SAVE,    /* save [KIND]: the save screen (savCreate KIND, default 1 save) on the field */
	ITEM_LOAD,    /* load [ROW|continue]: from the title menu's LOAD GAME (or CONTINUE), circle through the continue
	                 screens until the game runs; ROW (1-4, 4 the autosave) is the load list row to pick, default the
	                 list's own cursor */
	ITEM_INGAME,  /* ingame: waits until the game runs a field scene (a --load-autosave boot), logs `- state` */
	ITEM_TALK,    /* talk FILE PROC: a random encounter at the talk's location, TALK, and the battle talk procedure */
	ITEM_OPTIONS, /* options [BUTTONS...]: the system menu's CONFIG row, then one button per 8 frames */
	ITEM_CMD,     /* cmd ROW [DEMON...]: a battle whose hero takes command menu row ROW every round (0 sword,
	                 1 gun, 2 comp, 3 item, 4 defend, 5 escape) */
	ITEM_CAMP_ITEM,   /* campitem ITEM: the camp opened, its ITEM tab's USE on ITEM and a target, the camp closed */
	ITEM_BATTLE_ITEM, /* battleitem ITEM [DEMON...]: a random encounter whose hero uses ITEM */
} drvItemKind_t;

#define CMD_ROW_GUN 1    /* cmd: the hero's GUN row */
#define SAVE_KEY_NONE 0xFFFFFFFFu /* saveanswers: no prompt answered on the open save screen */
#define SHOP_SELLS_MAX 5 /* shop: sell plan entries (ITEM COUNT pairs) */
#define SHOP_QTY_PRESSES_MAX 120 /* shop: presses on one quantity box before the count is taken as it is */
#define BATTLE_ITEM_ENCOUNTERS_MAX 5 /* battleitem: encounters walked into until the item is used */
#define RAG_PICKS_MAX 5   /* rag: gem picks of one trade (3, and a gem that fits none twice) */
#define FUSION_ROWS 4    /* fusion: the cathedral's top menu rows */
#define CMD_ROW_ESCAPE 5 /* cmd: the row past the hero's menu, the start menu's ESCAPE */

/* Rooms: per cell of the map, bits ROOM_ flags; per cell and direction (0 north, 1 east, 2 south, 3 west) whether
   the move was tried and whether it led to the next cell. */
#define ROOM_SIZE 128
#define ROOM_CELLS (ROOM_SIZE * ROOM_SIZE)
#define ROOM_MAPS 27
#define ROOM_VISITED 0x01
#define ROOM_PRESS_WAIT 16  /* frames a press may take before the player moves; then the move counts as blocked */
#define ROOM_STALL 120      /* frames the player is busy (a sign, a lift) before circle presses go on */
#define ROOM_RETURNS_MAX 400
#define ROOM_EVENT_LINES 200 /* `- rooms event` lines logged at most */
#define ROOM_EVENT_MENU 900  /* frames of circle presses an event gets before cross */

typedef struct {
	u8 cell[ROOM_CELLS];
	u8 tried[ROOM_CELLS];  /* bit per direction */
	u8 open[ROOM_CELLS];   /* bit per direction: led to the next cell */
	u8 first[ROOM_CELLS];  /* search: the first direction of the path to the cell, 0xFF unseen */
	s16 queue[ROOM_CELLS];
	s32 map;
	s32 arrival;      /* next drvWarps row (then drvTriggers row) to arrive from */
	s32 cells, returns, arrivals, events;
	bool moving;      /* UP pressed from (fromX, fromY) facing fromDir; busySeen once the player left idle */
	bool busySeen;
	s32 fromX, fromY, fromDir;
	u32 pressAt, idleAt;
	s32 lastX, lastY, lastDir; /* the last idle cell on the map */
	bool requested;   /* a scene request back to the map is pending */
	bool eventRan;
	bool naming;      /* the name entry started (namingStart, namesEntered) */
	bool nameCleared; /* the entry's prefilled name was deleted */
	u32 namingStart;  /* the frame the running name entry started */
	u32 namesEntered; /* name entries started, the n-th name is the n-th letter */
	u32 eventAt;      /* the frame the running event started */
	bool done;
} drvRooms_t;

typedef enum {
	PHASE_NONE,  /* not started */
	PHASE_ENTER, /* waiting for the game state the item needs, then entering */
	PHASE_ENTERED, /* entry made, waiting for the state to start */
	PHASE_RUN,   /* running the budget */
	PHASE_END,   /* end requested, waiting for it */
} drvPhase_t;

/* When a savestate or loadstate request is made. */
typedef enum {
	STATE_AT_FRAME, /* at frame stateAt */
	STATE_AT_MOVIE, /* at the next movie frame */
	STATE_AT_CARD,  /* once a card command waits for its sync */
} drvStateWhen_t;

/* The player on the field: square, facing and the game's step counter. */
typedef struct {
	s32 scene;   /* SCENE_DUNGEON or SCENE_MAP2D */
	s32 map;
	s32 x, y;    /* dungeon: x and z; 2D map: the square */
	s32 dir;     /* dungeon: 0-4095; 2D map: the last pad direction */
	u32 steps;   /* steps the field has counted (dungeon: moon steps, after the encounter check) */
	bool bumping; /* dungeon: the bump against a wall runs */
	bool idle;   /* the pad moves the player and no move runs */
} drvPlayer_t;

typedef struct {
	drvItemKind_t kind;
	s32 args[ITEM_ARGS_MAX];
	s32 argCount;
	bool autoFight; /* battle: the AUTO command, no button presses after it */
	bool patrol;    /* walk: up along a dungeon corridor, turned around at each wall */
	char text[TAG_MAX + 1];
} drvItem_t;

/* fusion: the cathedral run of the next event item. */
typedef struct {
	s32 row;        /* top menu row (UNI_TOP_LEAVE leaves at once), -1 without a fusion item */
	bool fused;     /* the fusion ran (uniProc reached UNI_STATE_FUSE); the next top menu leaves */
	s32 downs;      /* presses down a pick list made looking for a row with a result */
	bool moveOn;    /* the last pick's result was refused: the pick list moves past that row first */
	s32 logged;     /* uniProc state << 8 | pick state last logged */
} drvFusion_t;

/* shop: the shop run of the next event item. */
typedef struct {
	bool on;
	s32 sells[SHOP_SELLS_MAX][2]; /* item, count */
	s32 sellCount;
	s32 sellIndex;  /* the plan entry being sold */
	s32 buyRow;     /* the list row being bought (the antique dealer's: looked at) */
	bool buyPending; /* circle taken on row buyRow; the next step moves on to the next row */
	s32 members;    /* rows of the member list (0 before it opens, as in a shop that sells no equipment) */
	s32 member;     /* the member list row picked */
	bool buysDone;
	bool sellsDone;
	bool sellCapped; /* the sale's count went past what the money cap lets the player sell */
	s32 ups;        /* presses on the quantity box for this sale */
	s32 lastQty;    /* the quantity box's count before the last press */
	s32 logged;     /* mode << 8 | step last logged */
} drvShop_t;

/* rag: Rag's trades in the next event item. */
typedef struct {
	bool on;
	s32 entry;      /* the trade being made, drvRagTrades */
	bool started;   /* the top menu took the entry's row */
	bool left;      /* the entry's steps left the top menu */
	s32 picks[RAG_PICKS_MAX]; /* gem items picked in turn */
	s32 pickCount;
	s32 pick;
	s32 pendingKey; /* mode << 8 | step when circle took picks[pick], -1 none; the next step moves on */
	s32 logged;     /* mode << 8 | step last logged */
} drvRag_t;

/* A player's battle choice for one member: the command, its skill (MAGIC, EXTRA) and the enemy group. */
typedef struct {
	gameTask_t *menu; /* the member menu it was made on, NULL none */
	s16 chr;
	s16 cmd;          /* gameBattleCmd_t */
	s16 skill;        /* -1 none; ITEM: the item */
	s16 group;
	s16 slot;         /* ITEM: the party slot of the member it cures */
	s16 kind;         /* battleitem: the item's ITEM_PAR_TARGET, -1 for the other choices */
} drvBattleChoice_t;

typedef struct {
	bool started;
	bool finished;
	bool paced;
	s32 logFd;
	u32 frames;      /* game loop frames since the driver started */
	s32 index;       /* result line number */
	drvItem_t item;  /* the waiting item, kind ITEM_NONE between items */
	u32 itemStart;   /* frame the waiting item started */
	u32 budget;      /* frames budget of scene items */
	drvPhase_t phase;
	u32 phaseStart;  /* frame the current phase started */
	u32 entered;     /* frames from the item start to the state start */
	u32 expStart;    /* autobattle: the hero's EXP at the battle start */
	const drvEventCaller_t *caller; /* event: the procedure's caller entry, NULL when it runs by itself */
	s32 reached;     /* event with a caller: frames from the item start until the pc entered the procedure, -1 before */
	bool procEntered; /* event with a caller, talk: a command of the procedure ran (driver_event_cmd) */
	const drvTalkSetup_t *talk; /* talk: the code, type, hero level, location and encounter roll */
	u8 *talkWork;    /* talk: the talk script's work once BtTalkRun started it, NULL before */
	bool skipped;    /* title: the attract text was skipped */
	s32 lastState;   /* battle: battle main task state, -1 before it runs */
	bool movieSkip;  /* movie playback reads START */
	s32 enemy;       /* boss: enemy demon of group 0 when the fight started, -1 before */
	u32 idleSince;   /* boss: last frame the event ran before the fight */
	s32 windows;     /* boss, event with a caller: event windows (yes/no, choice) opened so far */
	bool windowOpen;
	s32 rolls;       /* boss, event with a caller: random rolls the event made so far */
	s32 fights;      /* boss, event with a caller: fights started so far */
	bool inFight;
	s32 bitsScene;   /* boss, event with a caller: scene kind and map where the path's event bits were last set */
	s32 bitsMap;
	bool pathSetUp;  /* boss, event: the path's party, stock, item and bits were applied */
	bool fight;      /* battle: end requested, the party attacks (circle) until the field is back */
	const char *fightResult; /* encounter items: the result logged once the party has fought the encounter to its end */
	bool fightOut;   /* between items: the party fights a battle an item left running to its end */
	u32 fightOutStart;
	gameLocation_t location; /* field target; also where event and battle items run */
	bool hasLocation;
	s32 background;  /* event: 2D map background (Get2dBgNo) the location needs, 0 for the first */
	bool sceneRequested; /* event, battle: the location scene was requested */
	bool talkBlocksScene; /* the location request waits for a field talk to close */
	s32 lastScene;   /* scene kind and map of the last `- scene` line */
	s32 lastMap;
	u32 pressButtons;
	u32 pressEvery;
	u32 ovlLoaded;   /* bit per overlay id loaded since the waiting item started */
	s32 overlay;     /* overlay in the slot (last loaded), -1 before the first load */
	bool overlayRequested; /* event: the battle overlay load was queued */
	gameTask_t *saveTask; /* save: the save screen task */
	bool walking;    /* walk: the buttons are held from the frame after walkStart */
	u32 walkStart;
	s32 walkMoves;   /* walk: moves made (a square, a facing change or a wall bump) */
	bool walkTurn;   /* patrol: the last move was a bump, so the next one turns around */
	u32 walkIdleAt;  /* talk: the last frame the walk to the encounter was idle */
	drvPlayer_t player; /* walk: the player after the last move */
	s32 enemyAct;    /* enemyact: the enemies' action roll, -1 the game's */
	s32 retryLimit;  /* retry: windows answered Retry before Give up; -1 without a retry item (no answers, no lines) */
	s32 retryCount;  /* retry: windows answered so far */
	bool retryOpen;  /* retry: the window was open in the last frame */
	bool fightLogged; /* retry: the `- fight` line of the running battle is written */
	bool cmdRowLogged; /* cmd: the `- battle cmd` line of the running battle is written */
	s32 useCount;     /* campitem, battleitem: the carried count of the item at the start */
	s32 useTarget;    /* campitem, battleitem: the member the item is used on, -1 none */
	bool useDone;     /* campitem: the item was used or refused, the camp is left; battleitem: its count dropped */
	s32 useBattles;   /* battleitem: encounters begun */
	bool campListed;  /* campitem: the item list was searched (`- campitem list` logged) */
	bool campTargeted; /* campitem: the party list was searched (`- campitem target` logged) */
	drvBattleChoice_t choice; /* boss with a party: the choice of the member whose menu is open */
	s32 battleRound;  /* boss with a party: rounds begun (start menus opened) */
	bool startMenuOpen;
	s32 summonRound;  /* boss with a party: the round the hero last chose COMP SUMMON in */
	s32 cureRound;    /* boss with a party: the round of cureMask */
	u32 cureMask;     /* bit per chr a member chose to cure in round cureRound */
	const char *optionsNext; /* options, keys: the next button word of the item text */
	s32 keysLeft;     /* keys, queue: presses left of the current word */
	const char *queueNext; /* queue: the next word of queue, NULL before the scene item runs */
	char queue[QUEUE_MAX];
	drvRooms_t rooms;
	drvFusion_t fusion;
	drvShop_t shop;
	drvRag_t rag;
	bool loadPressed; /* load: circle pressed on the item's title menu row */
	bool loadInGame;  /* load: the system menu's LOAD on the field */
	bool loadScreen;  /* load in game: the LOAD screen (bootSysMenuRestart) ran */
	char answers[TAG_MAX + 1]; /* answers: window answers of the next event or talk item after its path, "" none */
	s32 answered;     /* answers: windows opened since the item's procedure ran */
	s32 answeredLogged; /* answers: the last window logged */
	bool answerOpen;
	char answer;      /* answers: the answer of the open window */
	char saveAnswers[TAG_MAX + 1]; /* saveanswers: answers of the save screens' prompts, "" none */
	s32 saveAnswered; /* saveanswers: prompts answered so far */
	u32 saveKey;      /* saveanswers: mode << 16 | step of the prompt answered last, SAVE_KEY_NONE with no screen */
	char saveAnswer;  /* saveanswers: the answer of prompt saveKey */
	bool saveMissed;  /* saveanswers: a save screen closed with answers left; the item ends missed */
	const drvBranch_t *branch; /* answers: the path an event item's windows need, NULL none */
	u32 windowSeen[WINDOW_SEEN_MAX]; /* answers, boss: file << 16 | pc of the windows answered past the text */
	s32 windowSeenCount;
	u32 keysButtons;  /* keys: the buttons of the current word */
	u32 optionsLast;  /* options: the frame of the last press, or of the screen's start */
	s32 stateRequest; /* savestate, loadstate: STATE_REQUEST_ value to make at frame stateAt, 0 for none */
	u32 stateAt;
	drvStateWhen_t stateWhen;
	s32 stateCounts[STATE_COUNTS]; /* the save state counts already logged */
	s32 autosaveWrites;            /* the autosave writes already logged */
	s32 autosaveShown;             /* frames the autosave indicator has shown so far */
	s32 quitShown;                 /* frames the quit prompt has shown so far */
	bool nameShown;   /* a name entry ran in the last frame */
	bool naming;      /* press circle: the name entry ran in the last frame */
	u32 namingStart;  /* press circle: the frame the running name entry started */
	u32 namesEntered; /* press circle: name entries started, the n-th name is the n-th letter */
	bool soak;        /* soak: picks the next items when the written ones have run */
	u32 soakRand;     /* soak: xorshift state, seeded by the item, never the game's generator */
	u32 soakEnd;      /* soak: the frame the soak ends */
	u32 soakFree;     /* soak: the last frame the field ran with nothing open, or the title menu waited */
	const char *soakResume; /* soak: the script line after the soak item */
	s32 replayFd;     /* replay: the item file, or -1 */
	bool replay;      /* replay: reads its items in place of the soak's picks */
	bool replayLineHeld; /* replay: replayLine holds a line read but not yet copied out */
	char replayLine[LINE_MAX];
	const char *next;
	char script[SCRIPT_MAX + 1];
	char soakScript[SOAK_SCRIPT_MAX];
	char line[LINE_MAX];
	drvTraceTag_t tag;
} drvWork_t;

/* The hooks take the game's arguments only, so the driver state is the one file-static. */
static drvWork_t drv;

static void drvLogWrite(const char *s) {
	if (drv.logFd >= 0)
		pcWrite(drv.logFd, s, drvStrLen(s));
}

static const char *drvGetKindName(drvItemKind_t kind) {
	switch (kind) {
	case ITEM_FRAMES: return "frames";
	case ITEM_WAIT: return "wait";
	case ITEM_PRESS: return "press";
	case ITEM_HOLD: return "hold";
	case ITEM_TAG: return "tag";
	case ITEM_WAITOVL: return "waitovl";
	case ITEM_PACE: return "pace";
	case ITEM_EXIT: return "exit";
	case ITEM_LOCATION: return "location";
	case ITEM_TITLE: return "title";
	case ITEM_NEWGAME: return "newgame";
	case ITEM_FIELD: return "field";
	case ITEM_EVENT: return "event";
	case ITEM_BATTLE: return "battle";
	case ITEM_MOVIE: return "movie";
	case ITEM_MAP2D: return "map2d";
	case ITEM_MAP3D: return "map3d";
	case ITEM_WARP: return "warp";
	case ITEM_ROOMS: return "rooms";
	case ITEM_BOSS: return "boss";
	case ITEM_SAVE: return "save";
	case ITEM_LOAD: return "load";
	case ITEM_INGAME: return "ingame";
	case ITEM_TALK: return "talk";
	case ITEM_WALK: return "walk";
	case ITEM_RETRY: return "retry";
	case ITEM_GIVE: return "give";
	case ITEM_BIT: return "bit";
	case ITEM_ALIGN: return "align";
	case ITEM_ENEMYACT: return "enemyact";
	case ITEM_ENCOUNT: return "encount";
	case ITEM_SAVESTATE: return "savestate";
	case ITEM_LOADSTATE: return "loadstate";
	case ITEM_OPTIONS: return "options";
	case ITEM_CMD: return "cmd";
	case ITEM_CAMP_ITEM: return "campitem";
	case ITEM_BATTLE_ITEM: return "battleitem";
	case ITEM_CLOSE: return "close";
	case ITEM_ALTENTER: return "altenter";
	case ITEM_SETTING: return "setting";
	case ITEM_LOSEDEVICE: return "losedevice";
	case ITEM_SOAK: return "soak";
	case ITEM_REPLAY: return "replay";
	case ITEM_RETURN: return "return";
	case ITEM_KEYS: return "keys";
	case ITEM_QUEUE: return "queue";
	case ITEM_ANSWERS: return "answers";
	case ITEM_SAVE_ANSWERS: return "saveanswers";
	case ITEM_FUSION: return "fusion";
	case ITEM_PARTY: return "party";
	case ITEM_JOIN: return "join";
	case ITEM_EQUIP: return "equip";
	case ITEM_RAG: return "rag";
	case ITEM_SHOP: return "shop";
	case ITEM_STOCK: return "stock";
	case ITEM_BAG: return "bag";
	case ITEM_MONEY: return "money";
	case ITEM_LEVEL: return "level";
	default: return "?";
	}
}

static bool drvIsSceneItem(drvItemKind_t kind) {
	return kind >= ITEM_TITLE;
}

/* Items that load a field scene and end on the running field. */
static bool drvIsFieldItem(drvItemKind_t kind) {
	return kind == ITEM_FIELD || kind == ITEM_MAP2D || kind == ITEM_MAP3D || kind == ITEM_WARP || kind == ITEM_ROOMS;
}

static u8 *drvGetBootWork(void) {
	gameTask_t *boot = BOOT_TASK;
	return boot != NULL ? boot->work : NULL;
}

static u8 *drvGetSceneWork(void) {
	gameTask_t *task = SCENE_TASK;
	return task != NULL ? task->work : NULL;
}

/* True when the message window shows its whole text and waits for a button (msgWinUpdate). */
static bool drvIsMsgWinWaiting(void) {
	return (MSG_WIN_MODE == MSG_WIN_MODE_WAIT || MSG_WIN_MODE == MSG_WIN_MODE_WAIT_LAST) && MSG_WIN_DRAW_STATE == MSG_WIN_DRAWN;
}

static gameFieldMode_t drvGetFieldMode(void) {
	u8 *work = drvGetSceneWork();
	return work != NULL ? (gameFieldMode_t)work[SCENE_WORK_MODE] : FIELD_MODE_NONE;
}

/* True when the field would open a menu on a pad press (scnUpdateMap2D, scnUpdateDungeon). */
static bool drvIsFieldIdle(void) {
	switch (SCENE_STATE[SCENE_CURRENT]) {
	case SCENE_MAP2D:
		return gameIsMapIdle() != 0;
	case SCENE_DUNGEON:
		return gameIsDungeonIdle() != 0;
	default:
		return false;
	}
}

static bool drvIsTaskRunning(u32 func);

/* Battle, cmd and talk items run a random encounter, which must end before the next item runs beside it. */
static bool drvIsEncounterItem(void) {
	return drv.item.kind == ITEM_BATTLE || drv.item.kind == ITEM_CMD || drv.item.kind == ITEM_TALK ||
	       drv.item.kind == ITEM_BATTLE_ITEM;
}

static bool drvIsTaskRunning(u32 func) {
	for (gameTask_t *task = TASK_LIST; task->next != TASK_LIST_END; task = (gameTask_t *)task->next)
		if (task->func == func)
			return true;
	return false;
}

/* The camp's task (Camp_OpenProc while it opens, then Camp_Proc) runs until its close ends, a few frames after the
   field takes the pad again. Its code and data are overlay 1's: another overlay loaded meanwhile replaces them under
   it (on the port a later overlay 1 load resets the data the live task reads). */
static bool drvIsCampRunning(void) {
	return drvIsTaskRunning(ADDR_Camp_Proc) || drvIsTaskRunning(ADDR_Camp_OpenProc);
}

/* An event's battle: BtUpdateTask runs from the battle command's start until the battle has ended. */
static bool drvIsEventBattleRunning(void) {
	return drvIsTaskRunning(ADDR_BtUpdateTask);
}

/* The overlay event procedure FILE PROC needs in the window. */
static s32 drvGetEventOverlay(s32 file, s32 proc) {
	s32 i;
	for (i = 0; i < EVENT_OVERLAY_COUNT; i++)
		if (drvEventOverlays[i].file == file && drvEventOverlays[i].proc == proc)
			return drvEventOverlays[i].overlay;
	return OVERLAY_BATTLE;
}

/* Where the field starts event procedure FILE PROC, or NULL when catalog_tables.h knows no location. */
static const drvEventLocation_t *drvFindEventLocation(s32 file, s32 proc) {
	s32 i;
	for (i = 0; i < EVENT_LOCATION_COUNT; i++)
		if (drvEventLocations[i].file == file && drvEventLocations[i].proc == proc)
			return &drvEventLocations[i];
	return NULL;
}

/* The catalog_tables.h caller entry of event procedure FILE PROC, or NULL when it runs by itself. */
static const drvEventCaller_t *drvFindEventCaller(s32 file, s32 proc) {
	s32 i;
	for (i = 0; i < EVENT_CALLER_COUNT; i++)
		if (drvEventCallers[i].file == file && drvEventCallers[i].proc == proc)
			return &drvEventCallers[i];
	return NULL;
}

/* The catalog_tables.h branch path to the window after ANSWERS' last of event FILE PROC, or NULL when a new game
   reaches it. */
static const drvBranch_t *drvFindBranch(s32 file, s32 proc, const char *answers) {
	u32 n = drvStrLen(answers);
	s32 i;
	u32 k;
	for (i = 0; n > 0 && i < BRANCH_COUNT; i++) {
		const drvBranch_t *b = &drvBranches[i];
		if (b->file != file || b->proc != proc || drvStrLen(b->path.answers) != n - 1)
			continue;
		for (k = 0; k + 1 < n && b->path.answers[k] == answers[k]; k++)
			;
		if (k + 1 == n)
			return b;
	}
	return NULL;
}

/* The catalog_tables.h talk of battle talk procedure FILE PROC, or NULL when no talk from 40:0 reaches it. */
static const drvTalk_t *drvFindTalk(s32 file, s32 proc) {
	s32 i;
	for (i = 0; i < TALK_COUNT; i++)
		if (drvTalks[i].file == file && drvTalks[i].proc == proc)
			return &drvTalks[i];
	return NULL;
}

/* Event with a caller and talk: the result logs `reached`, the frames until the procedure ran. */
static bool drvTracksReach(void) {
	return drv.caller != NULL || drv.item.kind == ITEM_TALK;
}

/* The event file and procedure the event item starts: the caller chain's start, else the procedure itself. */
static void drvGetEventStart(const drvItem_t *item, s32 *file, s32 *proc) {
	const drvEventCaller_t *c = drvFindEventCaller(item->args[0], item->args[1]);
	*file = c != NULL ? c->startFile : item->args[0];
	*proc = c != NULL ? c->start : item->args[1];
}

/* The battle main task while the field's battle mode runs and has no result yet (the encounter task frees itself
   once it has set one), else NULL. While the mode starts, its task word holds other values. */
static gameTask_t *drvGetBattleMain(void) {
	gameTask_t *scene = SCENE_TASK, *encount, *main;
	if (scene == NULL || scene->sleepFunc != FIELD_UPDATE_BATTLE || BATTLE_FIELD_RESULT != 0)
		return NULL;
	encount = *(gameTask_t **)(scene->work + SCENE_WORK_MODE_TASK);
	if (!drvIsGameAddress(encount) || !drvIsGameAddress(encount->work))
		return NULL;
	main = *(gameTask_t **)(encount->work + ENCOUNT_MAIN_TASK);
	return drvIsGameAddress(main) && drvIsGameAddress(main->work) ? main : NULL;
}

static gameBootState_t drvGetBootState(void) {
	u8 *work = drvGetBootWork();
	return work != NULL ? (gameBootState_t)work[BOOT_STATE] : BOOT_LOAD;
}

/* INDEX KIND ARGS STATUS [scene fields] frame=F vsync=V */
static bool drvIsEventRunning(void);
static s32 drvCountRoomTriggers(bool visited);
static void drvStartRooms(s32 map);

static u8 *drvGetTaskWork(u32 func);

/* The options screen's page, and the cursor row and value of that page. */
static char *drvAppendOptionsFields(char *p) {
	s32 page = drvGetOptionsPage();
	const u8 *work = drvGetTaskWork(ADDR_cfgProc);
	s32 row = page != 0 ? drvGetOptionsRow() : work != NULL ? *(const s16 *)(work + CFG_CURSOR_ROW) : -1;
	s32 value = page != 0 ? drvGetOptionsValue() : work != NULL ? *(const u16 *)(work + CFG_VALUES + 2 * row) : -1;
	p = drvAppendField(p, "page", page);
	p = drvAppendField(p, "row", row);
	return drvAppendField(p, "value", value);
}

/* " party=LEVEL:D1/D2/D3 equip=I0/../I6 hero=LEVEL" for a boss with a set party. */
static char *drvAppendBossParty(char *p, const drvBossParty_t *party) {
	s32 i;
	if (party->level == 0)
		return p;
	p = drvAppendField(p, "party", party->level);
	for (i = 0; i < BOSS_PARTY_DEMONS; i++) {
		*p++ = i == 0 ? ':' : '/';
		p = drvAppendInt(p, party->demons[i]);
	}
	p = drvAppendField(p, "equip", party->equip[0]);
	for (i = 1; i < EQUIP_SLOTS; i++) {
		*p++ = '/';
		p = drvAppendInt(p, party->equip[i]);
	}
	return drvAppendField(p, "hero", gameGetLevel(JOIN_HERO));
}

static void drvLogItem(const drvItem_t *item, const char *status) {
	char *p = drv.line;
	s32 i;
	p = drvAppendInt(p, drv.index++);
	*p++ = ' ';
	p = drvAppendStr(p, item->autoFight ? "autobattle" : item->patrol ? "patrol" : drvGetKindName(item->kind));
	if (item->kind == ITEM_TAG || item->kind == ITEM_OPTIONS || item->kind == ITEM_SETTING ||
		((item->kind == ITEM_SAVESTATE || item->kind == ITEM_LOADSTATE) && item->text[0] != '\0')) {
		*p++ = ' ';
		p = drvAppendStr(p, item->text);
	} else if (item->kind == ITEM_PRESS || item->kind == ITEM_HOLD || item->kind == ITEM_WALK) {
		p = drvAppendStr(p, " 0x");
		p = drvAppendHex(p, (u32)item->args[0]);
		*p++ = ' ';
		p = drvAppendInt(p, item->args[1]);
	} else {
		for (i = 0; i < item->argCount; i++) {
			*p++ = ' ';
			p = drvAppendInt(p, item->args[i]);
		}
	}
	*p++ = ' ';
	p = drvAppendStr(p, status);
	if (drvIsSceneItem(item->kind) && drv.phase != PHASE_NONE) {
		u8 *ev = EVENT_WORK;
		p = drvAppendField(p, "frames", (s32)(drv.frames - drv.itemStart));
		p = drvAppendField(p, "entered", (s32)drv.entered);
		p = drvAppendField(p, "boot", drvGetBootState());
		p = drvAppendField(p, "scene", SCENE_STATE[SCENE_CURRENT]);
		p = drvAppendField(p, "map", SCENE_LOCATION->map);
		p = drvAppendField(p, "x", SCENE_LOCATION->x);
		p = drvAppendField(p, "y", SCENE_LOCATION->y);
		p = drvAppendField(p, "dir", SCENE_LOCATION->dir);
		p = drvAppendField(p, "ev", ev != NULL ? (s32) * (u32 *)(ev + EVENT_STATE) : -1);
		if (drvTracksReach())
			p = drvAppendField(p, "reached", drv.reached);
		if (item->kind == ITEM_BOSS) {
			p = drvAppendField(p, "fights", drv.fights);
			p = drvAppendField(p, "windows", drv.windows);
			p = drvAppendField(p, "rolls", drv.rolls);
			p = drvAppendField(p, "align", gameGetAlign(JOIN_HERO) >> 8);
			p = drvAppendField(p, "enemy", drv.enemy);
			p = drvAppendField(p, "bstate", drv.lastState);
			p = drvAppendField(p, "fresult", BATTLE_FIELD_RESULT);
			p = drvAppendBossParty(p, &drvBosses[item->args[0]].party);
		}
		if (drvIsFieldItem(item->kind) || item->kind == ITEM_BOSS)
			p = drvAppendField(p, "mode", drvGetFieldMode());
		if (item->kind == ITEM_ROOMS) {
			p = drvAppendField(p, "cells", drv.rooms.cells);
			p = drvAppendField(p, "triggers", drvCountRoomTriggers(true));
			p = drvAppendField(p, "of", drvCountRoomTriggers(false));
			p = drvAppendField(p, "arrivals", drv.rooms.arrivals);
			p = drvAppendField(p, "returns", drv.rooms.returns);
			p = drvAppendField(p, "events", drv.rooms.events);
		}
		if (item->kind == ITEM_TITLE)
			p = drvAppendField(p, "skipped", drv.skipped);
		if (item->kind == ITEM_BATTLE || item->kind == ITEM_CMD || item->kind == ITEM_BATTLE_ITEM) {
			p = drvAppendField(p, "mode", drvGetFieldMode());
			p = drvAppendField(p, "bstate", drv.lastState);
			p = drvAppendField(p, "bresult", BATTLE_RESULT);
			p = drvAppendField(p, "fresult", BATTLE_FIELD_RESULT);
			p = drvAppendField(p, "exp", (s32)PARTY_HERO_EXP);
			p = drvAppendField(p, "macca", PARTY_MACCA);
			p = drvAppendField(p, "mag", PARTY_MAG);
		}
		if (item->kind == ITEM_OPTIONS && drv.phase == PHASE_RUN)
			p = drvAppendOptionsFields(p);
		if (item->kind == ITEM_TALK) {
			p = drvAppendField(p, "code", drv.talk->code);
			p = drvAppendField(p, "bstate", drv.lastState);
		}
	}
	if (item->kind == ITEM_WALK && drv.walking) {
		p = drvAppendField(p, "frames", (s32)(drv.frames - drv.walkStart));
		p = drvAppendField(p, "moves", drv.walkMoves);
		p = drvAppendField(p, "scene", drv.player.scene);
		p = drvAppendField(p, "map", drv.player.map);
		p = drvAppendField(p, "x", drv.player.x);
		p = drvAppendField(p, "y", drv.player.y);
		p = drvAppendField(p, "dir", drv.player.dir);
		p = drvAppendField(p, "steps", (s32)drv.player.steps);
		p = drvAppendField(p, "mode", drvGetFieldMode());
		p = drvAppendField(p, "ev", drvIsEventRunning());
		p = drvAppendField(p, "enc", gameGetEncountRate());
	}
	p = drvAppendField(p, "frame", (s32)drv.frames);
	p = drvAppendField(p, "vsync", gameVSync(-1));
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Parses up to `max` numbers into item->args; returns how many. */
/* The use items, Ointment to Indulgence. */
static bool drvIsUseItem(s32 item) {
	return item >= ITEM_USE_FIRST && item <= ITEM_USE_LAST;
}

static s32 drvParseArgs(const char *p, drvItem_t *item, s32 max) {
	s32 n = 0;
	while (n < max) {
		const char *q = drvParseInt(p, &item->args[n]);
		if (q == NULL)
			break;
		p = q;
		n++;
	}
	item->argCount = n;
	return n;
}

static const drvButton_t drvButtons[] = {
	{"select", PAD_SELECT}, {"start", PAD_START}, {"up", PAD_UP}, {"right", PAD_RIGHT},
	{"down", PAD_DOWN}, {"left", PAD_LEFT}, {"l2", PAD_L2}, {"r2", PAD_R2}, {"l1", PAD_L1},
	{"r1", PAD_R1}, {"triangle", PAD_TRIANGLE}, {"circle", PAD_CIRCLE}, {"cross", PAD_CROSS},
	{"square", PAD_SQUARE}, {"none", 0},
};

/* Parses [AFTER|movie|card] of savestate and loadstate: args[0] AFTER, args[1] a drvStateWhen_t, text the word. */
static bool drvParseState(const char *p, drvItem_t *item) {
	static const char *const words[] = {"", "movie", "card"};
	s32 when;
	item->args[0] = 0;
	item->args[1] = STATE_AT_FRAME;
	while (drvIsSpace(*p)) p++;
	for (when = STATE_AT_MOVIE; when <= STATE_AT_CARD; when++) {
		if (drvMatchWord(&p, words[when])) {
			item->args[1] = when;
			drvCopyWord(words[when], item->text, TAG_MAX);
			return true;
		}
	}
	return drvParseArgs(p, item, 1) >= 0;
}

/* Parses KIND MAP X Y [DIR] with KIND a field scene (0 2D map, 1 dungeon). */
static bool drvParseLocation(const char *p, drvItem_t *item) {
	return drvParseArgs(p, item, 5) >= 4 && item->args[0] >= SCENE_MAP2D && item->args[0] <= SCENE_DUNGEON;
}

/* Parses one script line; ITEM_NONE for blank, comment or unknown lines. */
static const char *drvParseLine(const char *p, drvItem_t *item) {
	const char *q;
	s32 i;
	item->kind = ITEM_NONE;
	item->argCount = 0;
	item->autoFight = false;
	item->patrol = false;
	for (i = 0; i < 6; i++)
		item->args[i] = 0;
	item->text[0] = '\0';
	while (drvIsSpace(*p))
		p++;
	if (drvMatchWord(&p, "frames")) {
		if (drvParseArgs(p, item, 1) == 1)
			item->kind = ITEM_FRAMES;
	} else if (drvMatchWord(&p, "wait")) {
		if (drvParseArgs(p, item, 1) == 1)
			item->kind = ITEM_WAIT;
	} else if (drvMatchWord(&p, "press")) {
		q = drvParseButtons(p, drvButtons, sizeof(drvButtons) / sizeof(drvButtons[0]), &item->args[0]);
		if (q != NULL && drvParseInt(q, &item->args[1]) != NULL)
			item->kind = ITEM_PRESS;
	} else if (drvMatchWord(&p, "hold")) {
		q = drvParseButtons(p, drvButtons, sizeof(drvButtons) / sizeof(drvButtons[0]), &item->args[0]);
		if (q != NULL && drvParseInt(q, &item->args[1]) != NULL)
			item->kind = ITEM_HOLD;
	} else if (drvMatchWord(&p, "walk")) {
		q = drvParseButtons(p, drvButtons, sizeof(drvButtons) / sizeof(drvButtons[0]), &item->args[0]);
		if (q != NULL && drvParseInt(q, &item->args[1]) != NULL)
			item->kind = ITEM_WALK;
	} else if (drvMatchWord(&p, "patrol")) {
		if (drvParseArgs(p, item, 1) == 1) {
			item->kind = ITEM_WALK;
			item->patrol = true;
			item->args[1] = item->args[0];
			item->args[0] = PAD_UP;
		}
	} else if (drvMatchWord(&p, "retry")) {
		if (drvParseArgs(p, item, 1) == 1 && item->args[0] >= 0)
			item->kind = ITEM_RETRY;
	} else if (drvMatchWord(&p, "tag")) {
		drvCopyWord(p, item->text, TAG_MAX);
		if (item->text[0] != '\0')
			item->kind = ITEM_TAG;
	} else if (drvMatchWord(&p, "waitovl")) {
		s32 n = drvParseArgs(p, item, 2);
		if (n >= 1 && item->args[0] >= 0 && item->args[0] < OVERLAY_COUNT) {
			item->kind = ITEM_WAITOVL;
			if (n == 1)
				item->args[1] = WAITOVL_DEFAULT_MAX;
		}
	} else if (drvMatchWord(&p, "pace")) {
		while (drvIsSpace(*p))
			p++;
		item->kind = ITEM_PACE;
		item->args[0] = drvMatchWord(&p, "on");
		item->argCount = 1;
	} else if (drvMatchWord(&p, "exit")) {
		item->kind = ITEM_EXIT;
	} else if (drvMatchWord(&p, "ingame")) {
		item->kind = ITEM_INGAME;
	} else if (drvMatchWord(&p, "title")) {
		item->kind = ITEM_TITLE;
	} else if (drvMatchWord(&p, "newgame")) {
		if (drvParseArgs(p, item, 1) == 0) {
			item->args[0] = TITLE_CHOICE_NEW;
			item->argCount = 1;
		}
		if (item->args[0] == TITLE_CHOICE_NEW || item->args[0] == TITLE_CHOICE_NEW_EXPERT)
			item->kind = ITEM_NEWGAME;
	} else if (drvMatchWord(&p, "field")) {
		if (drvParseLocation(p, item))
			item->kind = ITEM_FIELD;
	} else if (drvMatchWord(&p, "location")) {
		if (drvParseLocation(p, item))
			item->kind = ITEM_LOCATION;
	} else if (drvMatchWord(&p, "event")) {
		/* Only BtTalkRun runs the battle talk files, with the talk command table: the talk item gives that state. */
		if (drvParseArgs(p, item, 2) == 2)
			item->kind = drvFindTalk(item->args[0], item->args[1]) != NULL ? ITEM_TALK : ITEM_EVENT;
	} else if (drvMatchWord(&p, "talk")) {
		if (drvParseArgs(p, item, 2) == 2 && drvFindTalk(item->args[0], item->args[1]) != NULL)
			item->kind = ITEM_TALK;
	} else if (drvMatchWord(&p, "movie")) {
		while (drvIsSpace(*p)) p++;
		item->kind = ITEM_MOVIE;
		item->args[0] = drvMatchWord(&p, "skip");
		item->argCount = 1;
	} else if (drvMatchWord(&p, "map2d")) {
		if (drvParseArgs(p, item, 1) == 1 && item->args[0] >= 0 && item->args[0] < PLACE_TABLE_COUNT && drvPlace2D[item->args[0]].valid)
			item->kind = ITEM_MAP2D;
	} else if (drvMatchWord(&p, "map3d")) {
		if (drvParseArgs(p, item, 4) == 4 && item->args[0] >= 0 && item->args[0] < PLACE_TABLE_COUNT && drvPlaceMap[item->args[0]] != 255)
			item->kind = ITEM_MAP3D;
	} else if (drvMatchWord(&p, "warp")) {
		if (drvParseArgs(p, item, 1) == 1 && item->args[0] >= 0 && item->args[0] < WARP_COUNT)
			item->kind = ITEM_WARP;
	} else if (drvMatchWord(&p, "rooms")) {
		if (drvParseArgs(p, item, 1) == 1 && item->args[0] >= 0 && item->args[0] < ROOM_MAPS)
			item->kind = ITEM_ROOMS;
	} else if (drvMatchWord(&p, "boss")) {
		if (drvParseArgs(p, item, 1) == 1 && item->args[0] >= 0 && item->args[0] < BOSS_TABLE_COUNT)
			item->kind = ITEM_BOSS;
	} else if (drvMatchWord(&p, "battle") || (item->autoFight = drvMatchWord(&p, "autobattle"))) {
		s32 n = drvParseArgs(p, item, PARTY_SLOTS - 1);
		item->kind = ITEM_BATTLE;
		for (i = 0; i < n; i++) {
			if (item->args[i] < 0 || item->args[i] > DEMON_MAX)
				item->kind = ITEM_NONE;
		}
	} else if (drvMatchWord(&p, "cmd")) {
		s32 n = drvParseArgs(p, item, PARTY_SLOTS);
		item->kind = n >= 1 && item->args[0] >= 0 && item->args[0] <= CMD_ROW_ESCAPE ? ITEM_CMD : ITEM_NONE;
		for (i = 1; i < n; i++) {
			if (item->args[i] < 0 || item->args[i] > DEMON_MAX)
				item->kind = ITEM_NONE;
		}
	} else if (drvMatchWord(&p, "campitem")) {
		item->kind = drvParseArgs(p, item, 1) == 1 && drvIsUseItem(item->args[0]) ? ITEM_CAMP_ITEM : ITEM_NONE;
	} else if (drvMatchWord(&p, "battleitem")) {
		s32 n = drvParseArgs(p, item, PARTY_SLOTS);
		item->kind = n >= 1 && drvIsUseItem(item->args[0]) ? ITEM_BATTLE_ITEM : ITEM_NONE;
		for (i = 1; i < n; i++) {
			if (item->args[i] < 0 || item->args[i] > DEMON_MAX)
				item->kind = ITEM_NONE;
		}
	} else if (drvMatchWord(&p, "load")) {
		bool resume;
		while (drvIsSpace(*p))
			p++;
		resume = drvMatchWord(&p, "continue");
		s32 n = resume ? 0 : drvParseArgs(p, item, 1);
		if (n == 0)
			item->args[0] = 0;
		item->args[1] = resume ? TITLE_ROW_CONTINUE : TITLE_ROW_LOAD;
		item->kind = n == 0 || (item->args[0] >= 1 && item->args[0] <= LOAD_ROWS) ? ITEM_LOAD : ITEM_NONE;
	} else if (drvMatchWord(&p, "give")) {
		item->kind = drvParseArgs(p, item, 2) == 2 ? ITEM_GIVE : ITEM_NONE;
	} else if (drvMatchWord(&p, "bit")) {
		item->kind = drvParseArgs(p, item, 1) == 1 ? ITEM_BIT : ITEM_NONE;
	} else if (drvMatchWord(&p, "align")) {
		item->kind = drvParseArgs(p, item, 1) == 1 ? ITEM_ALIGN : ITEM_NONE;
	} else if (drvMatchWord(&p, "enemyact")) {
		item->kind = drvParseArgs(p, item, 1) == 1 ? ITEM_ENEMYACT : ITEM_NONE;
	} else if (drvMatchWord(&p, "encount")) {
		item->kind = drvParseArgs(p, item, 1) == 1 && item->args[0] >= 0 && item->args[0] <= ENCOUNT_RATE_MAX ?
			ITEM_ENCOUNT : ITEM_NONE;
	} else if (drvMatchWord(&p, "savestate")) {
		item->kind = drvParseState(p, item) ? ITEM_SAVESTATE : ITEM_NONE;
	} else if (drvMatchWord(&p, "loadstate")) {
		item->kind = drvParseState(p, item) ? ITEM_LOADSTATE : ITEM_NONE;
	} else if (drvMatchWord(&p, "close")) {
		item->kind = ITEM_CLOSE;
	} else if (drvMatchWord(&p, "altenter")) {
		item->kind = ITEM_ALTENTER;
	} else if (drvMatchWord(&p, "losedevice")) {
		item->kind = ITEM_LOSEDEVICE;
	} else if (drvMatchWord(&p, "soak")) {
		item->kind = drvParseArgs(p, item, 2) == 2 && item->args[1] > 0 ? ITEM_SOAK : ITEM_NONE;
	} else if (drvMatchWord(&p, "replay")) {
		drvCopyWord(p, item->text, TAG_MAX);
		if (item->text[0] != '\0')
			item->kind = ITEM_REPLAY;
	} else if (drvMatchWord(&p, "return")) {
		item->kind = ITEM_RETURN;
	} else if (drvMatchWord(&p, "setting")) {
		s32 n = 0;
		while (drvIsSpace(*p))
			p++;
		while (*p != '\0' && *p != '\n' && n < TAG_MAX)
			item->text[n++] = *p++;
		item->text[n] = '\0';
		if (n > 0)
			item->kind = ITEM_SETTING;
	} else if (drvMatchWord(&p, "options")) {
		s32 n = 0;
		while (drvIsSpace(*p))
			p++;
		while (*p != '\0' && *p != '\n' && n < TAG_MAX)
			item->text[n++] = *p++;
		item->text[n] = '\0';
		item->kind = ITEM_OPTIONS;
	} else if (drvMatchWord(&p, "keys")) {
		s32 n = 0;
		while (drvIsSpace(*p))
			p++;
		while (*p != '\0' && *p != '\n' && n < TAG_MAX)
			item->text[n++] = *p++;
		item->text[n] = '\0';
		item->kind = ITEM_KEYS;
	} else if (drvMatchWord(&p, "queue")) {
		s32 n = 0;
		while (drvIsSpace(*p))
			p++;
		while (*p != '\0' && *p != '\n' && n < TAG_MAX)
			item->text[n++] = *p++;
		item->text[n] = '\0';
		item->kind = ITEM_QUEUE;
	} else if (drvMatchWord(&p, "answers")) {
		s32 n = 0;
		while (drvIsSpace(*p))
			p++;
		while (*p != '\0' && *p != '\n' && !drvIsSpace(*p) && n < TAG_MAX)
			item->text[n++] = *p++;
		item->text[n] = '\0';
		item->kind = ITEM_ANSWERS;
	} else if (drvMatchWord(&p, "saveanswers")) {
		s32 n = 0;
		while (drvIsSpace(*p))
			p++;
		while (*p != '\0' && *p != '\n' && !drvIsSpace(*p) && n < TAG_MAX)
			item->text[n++] = *p++;
		item->text[n] = '\0';
		item->kind = ITEM_SAVE_ANSWERS;
	} else if (drvMatchWord(&p, "fusion")) {
		item->kind = drvParseArgs(p, item, 1) == 1 && item->args[0] >= 0 && item->args[0] < FUSION_ROWS ? ITEM_FUSION
		                                                                                              : ITEM_NONE;
	} else if (drvMatchWord(&p, "rag")) {
		item->kind = drvParseArgs(p, item, 0) == 0 ? ITEM_RAG : ITEM_NONE;
	} else if (drvMatchWord(&p, "shop")) {
		s32 n = drvParseArgs(p, item, SHOP_SELLS_MAX * 2);
		item->kind = n % 2 == 0 ? ITEM_SHOP : ITEM_NONE;
	} else if (drvMatchWord(&p, "join")) {
		item->kind = drvParseArgs(p, item, 1) == 1 && item->args[0] >= 1 && item->args[0] <= 3 ? ITEM_JOIN : ITEM_NONE;
	} else if (drvMatchWord(&p, "equip")) {
		item->kind = drvParseArgs(p, item, 3) == 3 && item->args[1] >= 0 && item->args[1] < EQUIP_SLOTS ? ITEM_EQUIP
		                                                                                               : ITEM_NONE;
	} else if (drvMatchWord(&p, "party")) {
		s32 n = drvParseArgs(p, item, PARTY_SLOTS - 1);
		item->kind = ITEM_PARTY;
		for (i = 0; i < n; i++)
			if (item->args[i] < 0 || item->args[i] > DEMON_MAX)
				item->kind = ITEM_NONE;
	} else if (drvMatchWord(&p, "stock")) {
		item->kind = drvParseArgs(p, item, 2) == 2 && item->args[0] >= 0 && item->args[0] <= item->args[1] &&
			item->args[1] <= DEMON_MAX ? ITEM_STOCK : ITEM_NONE;
	} else if (drvMatchWord(&p, "bag")) {
		item->kind = drvParseArgs(p, item, 1) == 1 ? ITEM_BAG : ITEM_NONE;
	} else if (drvMatchWord(&p, "money")) {
		item->kind = drvParseArgs(p, item, 2) == 2 ? ITEM_MONEY : ITEM_NONE;
	} else if (drvMatchWord(&p, "level")) {
		item->kind = drvParseArgs(p, item, 1) == 1 && item->args[0] >= 1 && item->args[0] <= PATH_HERO_LEVEL ? ITEM_LEVEL : ITEM_NONE;
	} else if (drvMatchWord(&p, "save")) {
		if (drvParseArgs(p, item, 1) == 0) {
			item->args[0] = SAVE_KIND_SAVE;
			item->argCount = 1;
		}
		item->kind = ITEM_SAVE;
	}
	while (*p != '\0' && *p != '\n')
		p++;
	if (*p == '\n')
		p++;
	return p;
}

static void drvFinish(void) {
	drvLogWrite("done\n");
	pcClose(drv.logFd);
	drv.logFd = -1;
	drv.finished = true;
	drvExitRun();
}

static void drvStart(void) {
	s32 fd, len;
	drv.started = true;
	drv.budget = BUDGET_DEFAULT;
	drv.lastScene = SCENE_NONE;
	drv.overlay = -1;
	drv.retryLimit = -1;
	drv.enemyAct = -1;
	drv.fusion.row = -1;
	drv.replayFd = -1;
	drv.logFd = pcCreate(LOG_PATH);
	drv.next = drv.script;
	for (s32 i = 0; i < STATE_COUNTS; i++)
		drv.stateCounts[i] = drvGetStateCount(i);
	drv.autosaveWrites = drvGetAutosaveWrites();
	fd = pcOpen(SCRIPT_PATH, 0);
	len = fd >= 0 ? pcRead(fd, drv.script, SCRIPT_MAX) : -1;
	if (fd >= 0)
		pcClose(fd);
	if (len < 0) {
		drvLogWrite("noscript\n");
		drvFinish();
		return;
	}
	drv.script[len] = '\0';
}

/* The title task's work while the title runs, or NULL. */
static u8 *drvGetTitleWork(void) {
	u8 *boot = drvGetBootWork();
	gameTask_t *title;
	if (boot == NULL || boot[BOOT_STATE] != BOOT_TITLE)
		return NULL;
	title = *(gameTask_t **)(boot + BOOT_TITLE_TASK);
	if (title == NULL || title->func != ADDR_ttlUpdateTask)
		return NULL;
	return title->work;
}

static u8 *drvGetCardList(gameTask_t *save);

/* The title's load list card work while the list waits for a file choice, else NULL. */
static u8 *drvGetLoadList(void) {
	u8 *title = drvGetTitleWork();
	gameTask_t *menu, *inner, *save;
	if (title == NULL || title[TITLE_STATE] != TITLE_MENU)
		return NULL;
	menu = *(gameTask_t **)(title + TITLE_MENU_TASK);
	inner = menu != NULL ? *(gameTask_t **)menu->work : NULL;
	save = inner != NULL && inner->work != NULL ? *(gameTask_t **)(inner->work + TITLE_SAVE_TASK) : NULL;
	return drvGetCardList(save);
}

/* The load list card work of save screen task SAVE while the list waits for a file choice, else NULL. */
static u8 *drvGetCardList(gameTask_t *save) {
	gameTask_t *card;
	u8 *work;
	if (save == NULL || save->status != 1 || save->work == NULL)
		return NULL;
	work = save->work;
	if (*(s16 *)(work + SAVE_STEP) != SAVE_STEP_SELECT || *(u16 *)(work + SAVE_SUB_STEP) != SAVE_SUB_STEP_LIST)
		return NULL;
	card = *(gameTask_t **)(work + SAVE_CARD_TASK);
	return card != NULL && card->status == 1 ? card->work : NULL;
}

/* The title's inner menu task, or NULL. */
static gameTask_t *drvGetTitleInner(void) {
	u8 *title = drvGetTitleWork();
	gameTask_t *menu;
	if (title == NULL || title[TITLE_STATE] != TITLE_MENU)
		return NULL;
	menu = *(gameTask_t **)(title + TITLE_MENU_TASK);
	return menu != NULL ? *(gameTask_t **)menu->work : NULL;
}

/* Load: DOWN until the title menu's cursor is on the item's row (LOAD GAME or CONTINUE) and the load list's on the
   item's row, then circle. */
static u32 drvGetLoadButtons(void) {
	u8 *card = drvGetLoadList();
	gameTask_t *inner = drvGetTitleInner();
	if (card == NULL && inner != NULL && inner->func == ADDR_ttlScreenMenu) {
		if (*(s16 *)(inner->work + TITLE_CURSOR) != drv.item.args[1])
			return PAD_DOWN;
		drv.loadPressed = true;
	}
	if (drv.item.args[0] > 0 && card != NULL && *(s16 *)(card + SAVE_CARD_CURSOR) != drv.item.args[0] - 1)
		return PAD_DOWN;
	return PAD_CIRCLE;
}

/* True once the title menu has taken a LOAD GAME or CONTINUE press with no file: its no-file message (ttlScreenSaveMsg)
   and the menu shown again. */
static bool drvIsTitleNoFile(void) {
	gameTask_t *inner = drvGetTitleInner();
	return inner != NULL && (inner->func == ADDR_ttlScreenSaveMsg || inner->func == ADDR_ttlScreenShowMenu);
}

/* Moves the title to its menu the way START does during the attract text. Returns the inner menu work once it
   waits for a result, else NULL. */
static u8 *drvGetTitleMenu(void) {
	u8 *title = drvGetTitleWork();
	gameTask_t *menu, *inner;
	u8 *innerWork;
	if (title == NULL)
		return NULL;
	if (title[TITLE_STATE] >= TITLE_ATTRACT_FIRST && title[TITLE_STATE] <= TITLE_ATTRACT_LAST) {
		title[TITLE_STATE] = TITLE_SKIP;
		drv.skipped = true;
		return NULL;
	}
	if (title[TITLE_STATE] != TITLE_MENU)
		return NULL;
	menu = *(gameTask_t **)(title + TITLE_MENU_TASK);
	if (menu == NULL)
		return NULL;
	inner = *(gameTask_t **)menu->work;
	if (inner == NULL || inner->status != 1)
		return NULL;
	innerWork = inner->work;
	return *(s16 *)(innerWork + TITLE_INNER_RESULT) == -1 ? innerWork : NULL;
}

static bool drvIsSceneUp(gameSceneKind_t kind) {
	gameTask_t *task = SCENE_TASK;
	return SCENE_STATE[SCENE_PENDING] == 0 && SCENE_STATE[SCENE_CURRENT] == kind && task != NULL &&
	       task->work != NULL && task->work[SCENE_WORK_LOADED] != 0;
}

static bool drvIsEventRunning(void) {
	u8 *ev = EVENT_WORK;
	return ev != NULL && *(u32 *)(ev + EVENT_STATE) != EVENT_IDLE;
}

static void drvSetLocation(const drvItem_t *item) {
	gameLocation_t *loc = &drv.location;
	loc->unk00 = 0;
	loc->kind = item->args[0];
	loc->map = item->args[1];
	loc->x = item->args[2];
	loc->y = item->args[3];
	loc->dir = item->argCount >= 5 ? item->args[4] : 0;
	loc->entry = DNG_ENTRY_WALK;
	loc->unk1C = 0;
	loc->unk20 = 0;
	drv.hasLocation = true;
}

/* The shop, heal, Rag or terminal menu (ops 59, 6C, 6D, 6E) of the running event, or NULL. */
static gameTask_t *drvGetEventMenu(void) {
	u8 *ev = EVENT_WORK;
	u32 op;
	gameTask_t *menu;
	if (!drvIsEventRunning())
		return NULL;
	op = *(u16 *)(ev + EVENT_CMD) + 0x40;
	menu = *(gameTask_t **)(ev + EVENT_CMD_TASK);
	if ((op != EVENT_OP_SHOP && op != EVENT_OP_HEAL && op != EVENT_OP_RAG && op != EVENT_OP_TERMINAL) ||
	    !drvIsGameAddress(menu))
		return NULL;
	return menu;
}

/* A shop, heal, Rag or terminal menu outlives evtStop. Kills it as it kills itself when the player leaves, so the
   event's op frees the menu's data file and goes on; a message cut off mid-step is reset. False when the event is
   in no such menu or the menu is not yet up. */
static bool drvCloseEventMenu(void) {
	gameTask_t *menu = drvGetEventMenu();
	bool terminal;
	if (menu == NULL)
		return false;
	terminal = *(u16 *)(EVENT_WORK + EVENT_CMD) + 0x40 == EVENT_OP_TERMINAL;
	if (*(u32 *)(EVENT_WORK + EVENT_CMD_STEP) != (terminal ? 3u : 1u) || (!terminal && menu->status == 0))
		return false;
	gameKillTask(menu);
	gameResetTalk();
	return true;
}

/* Ends the running event as the game does: evtStop, then msgResetTalk, else a talk window cut off mid-step
   leaves its step for the next event's first talk, which then writes through a window task it no longer has.
   False while the event's battle runs: evtStop leaves the battle's tasks running, and the next battle start runs a
   second battle beside them. The game never ends an event inside its battle. False while a shop, heal, Rag or
   terminal menu closes: its message box outlives evtStop and would run its talk beside the next event's, both on
   the one talk step (msgTalkRunStep), so the menu closes first and the event stops on a later frame. */
static bool drvStopEvent(void) {
	if (drvIsEventBattleRunning())
		return false;
	if (drvGetEventMenu() != NULL) {
		drvCloseEventMenu();
		return false;
	}
	gameStopEvent();
	gameResetTalk();
	return true;
}

/* A game over or end game on its way to the title (bootReturnToTitle's task): the game state is about to be freed,
   so an item that needs the game waits for the title and a new game. */
static bool drvIsReturningToTitle(void) {
	return drvGetBootState() == BOOT_GAME && drvIsTaskRunning(ADDR_bootUpdateReturnToTitle);
}

/* From the title: starts a new game (as `newgame`), true once its scene has loaded. In game: true once no scene
   is loading. */
static bool drvReachGame(void) {
	u8 *menu;
	if (drvIsReturningToTitle())
		return false;
	if (drvGetBootState() != BOOT_GAME) {
		menu = drvGetTitleMenu();
		if (menu != NULL)
			*(s16 *)(menu + TITLE_INNER_RESULT) = TITLE_CHOICE_NEW;
		return false;
	}
	return drvIsSceneUp((gameSceneKind_t)SCENE_STATE[SCENE_CURRENT]);
}

/* Requests the location scene as the event map-change command does; a running event would move on by itself, so
   it ends first. */
static bool drvRequestLocation(void) {
	static const u32 backgroundBits[] = {EVENT_BIT_BG1, EVENT_BIT_BG2, EVENT_BIT_BG3};
	s32 i;
	if (drvIsEventRunning() && !drvStopEvent())
		return false;
	/* scnRequest kills the field's tasks: a talk cut off mid-step (a chest's message) leaves its step for the next
	   event's first talk, which reads a message task it never opened. The player closes the message first. */
	drv.talkBlocksScene = MSG_TALK_STEP != 0;
	if (drv.talkBlocksScene)
		return false;
	if (drv.location.kind == SCENE_MAP2D)
		for (i = 0; i < drv.background; i++)
			gameSetEventBit(backgroundBits[i]);
	gameRequestScene(drv.location.kind, &drv.location);
	drv.sceneRequested = true;
	return true;
}

/* Event and battle: gets the game to the `location` scene, if one is set, and waits until it has loaded. */
static bool drvReachScene(void) {
	if (!drvReachGame())
		return false;
	if (!drv.hasLocation ||
	    (SCENE_STATE[SCENE_CURRENT] == drv.location.kind && SCENE_LOCATION->map == drv.location.map))
		return true;
	/* The camp's overlay 1 would be replaced under its live task by the new scene's. */
	if (!drv.sceneRequested && !drvIsCampRunning())
		drvRequestLocation();
	return false;
}

/* Party for a battle: the demons recruited into the COMP stock as a talk does and summoned into the first slots,
   then the hero joins through the event join command (first free slot, so the back row behind three demons). A new
   game's hero has no weapon (FIGHT then answers "not equipped"), so he gets the starting equipment D1ChrEquipInit
   gives partner HERO_EQUIP_FROM. */
static void drvFillParty(const drvItem_t *item, s32 first) {
	const u8 *equip = EQUIP_INIT_TABLE + (HERO_EQUIP_FROM - 1) * EQUIP_SLOTS;
	s32 cmd[EVENT_ARG0 / 4 + 1];
	s32 i;
	for (i = first; i < item->argCount; i++) {
		s32 chr = gameFindStockSpace();
		if (chr < 0)
			break;
		gameCreateDemon(chr, item->args[i]);
		gameSummonDemon(chr, i - first);
	}
	cmd[EVENT_ARG0 / 4] = JOIN_HERO;
	gameJoinParty(cmd);
	for (i = 0; i < EQUIP_SLOTS; i++)
		gameSetEquip(JOIN_HERO, i, equip[i]);
	gameSetCharParams(JOIN_HERO);
}

/* Partner CHR (1-3) gets his starting equipment, as D1ChrEquipInit gives it. */
static void drvSetStartEquip(s32 chr) {
	const u8 *equip = EQUIP_INIT_TABLE + (chr - 1) * EQUIP_SLOTS;
	for (s32 i = 0; i < EQUIP_SLOTS; i++)
		gameSetEquip(chr, i, equip[i]);
	gameSetCharParams(chr);
}

/* Demons FIRST-LAST in the free COMP stock records, as a talk recruit creates them, until the stock is full. */
static void drvFillStock(s32 first, s32 last) {
	s32 demon, chr;
	for (demon = first; demon <= last && (chr = gameFindStockSpace()) >= 0; demon++)
		gameCreateDemon(chr, demon);
}

/* A field reached straight from a new game has no party; in play the hero is in it from the opening on. */
static void drvAddHeroIfNoParty(void) {
	drvItem_t hero;
	if (gameCountParty() != 0)
		return;
	hero.argCount = 0;
	drvFillParty(&hero, 0);
}

/* The path the item follows: a boss item's up to the fight, an event item's with a caller until the event reaches
   the procedure; else NULL. */
static const drvPath_t *drvGetPath(void) {
	if (drv.item.kind == ITEM_BOSS && drv.phase == PHASE_ENTERED)
		return &drvBosses[drv.item.args[0]].path;
	if (drv.item.kind == ITEM_EVENT && drv.caller != NULL && drv.reached < 0 && drv.phase >= PHASE_ENTERED)
		return &drv.caller->path;
	return NULL;
}

/* The path whose bits and rolls the item sets: drvGetPath's, else an event's branch path. */
static const drvPath_t *drvGetSetupPath(void) {
	const drvPath_t *path = drvGetPath();
	if (path == NULL && drv.branch != NULL && drv.phase >= PHASE_ENTERED)
		return &drv.branch->path;
	return path;
}

/* The event bits the path needs; set again after each scene load the event makes (map change), which resets them. */
static void drvSetPathBits(const drvPath_t *path) {
	s32 i;
	for (i = 0; i < path->bitCount; i++) {
		u16 bit = drvPathBits[path->bits + i];
		if (bit & PATH_BIT_ON) gameSetEventBit(bit & ~PATH_BIT_ON);
		else gameClearEventBit(bit);
	}
	drv.bitsScene = SCENE_STATE[SCENE_CURRENT];
	drv.bitsMap = SCENE_LOCATION->map;
}

static bool drvHasBattles(const drvPath_t *path) {
	return path->fights != 0 || path->returns != 0;
}

/* The hero at LEVEL with its experience, his parameters and full HP. */
static void drvSetHeroLevel(s32 level) {
	gameSetLevel(JOIN_HERO, level);
	gameSetExp(JOIN_HERO, gameGetLevelExp(level));
	gameSetCharParams(JOIN_HERO);
	gameFillHp(JOIN_HERO);
}

/* A talk's hero as play has him at LEVEL: one level-up point per level, spread over the stats in turn. A new game's
   stats at level 36 die to the first strike of the Ginza B1 demons. */
static void drvSpreadHeroPoints(s32 level) {
	s8 *stats = (s8 *)(PARTY_RECORDS + JOIN_HERO * PARTY_RECORD_SIZE + CHR_BASE_STATS);
	s32 i;
	for (i = 0; i < level - 1; i++)
		if (stats[i % CHR_STAT_COUNT] < LVUP_STAT_MAX)
			stats[i % CHR_STAT_COUNT]++;
}

/* The hero's level-up points up to LEVEL as a fighter places them: each stat in turn up to LVUP_STAT_MAX, strength
   first, then agility (sword and gun hit), then vitality. */
static void drvSpendFighterPoints(s32 level) {
	static const u8 order[CHR_STAT_COUNT] = {CHR_STAT_STRENGTH, CHR_STAT_AGILITY, CHR_STAT_VITALITY,
	                                         CHR_STAT_LUCK,     CHR_STAT_INT,     CHR_STAT_MAGIC};
	s8 *stats = (s8 *)(PARTY_RECORDS + JOIN_HERO * PARTY_RECORD_SIZE + CHR_BASE_STATS);
	s32 points = level - 1, i;
	for (i = 0; i < CHR_STAT_COUNT && points > 0; i++)
		while (points > 0 && stats[order[i]] < LVUP_STAT_MAX) {
			stats[order[i]]++;
			points--;
		}
}

/* Every base stat of the hero at PATH_HERO_STAT; the level set after it computes HP and the rest. */
static void drvSetHeroStats(void) {
	s8 *stats = (s8 *)(PARTY_RECORDS + JOIN_HERO * PARTY_RECORD_SIZE + CHR_BASE_STATS);
	s32 i;
	for (i = 0; i < CHR_STAT_COUNT; i++)
		stats[i] = PATH_HERO_STAT;
}

/* Event with a caller: the hero level the path checks, and with battles (BATTLES: on the path or in the procedure) a
   hero who stands a round in them (a new game's hero has 18 HP). */
static void drvRaiseHero(const drvPath_t *path, bool battles) {
	s32 level = path->level;
	if (battles && level < PATH_HERO_LEVEL)
		level = PATH_HERO_LEVEL;
	if (level == 0)
		return;
	if (battles)
		drvSetHeroStats();
	drvSetHeroLevel(level);
}

/* A free COMP stock record: a full stock's records belong to the party, so the last record's character leaves it, as the
   party menu's release does. */
static void drvMakeStockRoom(void) {
	s32 chr = STOCK_FIRST + gameGetStockMax() - 1;
	if (gameFindStockSpace() >= 0)
		return;
	gameLeaveParty(chr);
	gameFreeChar(chr);
}

static const u16 BATTLE_PARTY[BOSS_PARTY_DEMONS] = {DEMON_VISHNU, DEMON_INDRA, DEMON_FUDOU_MYOUOU};

/* The party, partners, COMP stock demons, item, hero alignment and event bits a path needs. DEMONS: a battle party of
   the hero and these demons, else NULL for the hero alone if the party is empty. */
static void drvSetupPath(const drvPath_t *path, const u16 *demons) {
	drvItem_t party;
	s32 cmd[EVENT_ARG0 / 4 + 1];
	s32 i;
	if (demons != NULL) {
		party.argCount = BOSS_PARTY_DEMONS;
		for (i = 0; i < BOSS_PARTY_DEMONS; i++)
			party.args[i] = demons[i];
		drvFillParty(&party, 0);
	} else {
		drvAddHeroIfNoParty();
	}
	for (i = 1; i <= 3; i++) {
		if (!(path->partners & (1 << (i - 1)))) continue;
		cmd[EVENT_ARG0 / 4] = i;
		gameJoinParty(cmd);
		/* A partner who joins with no weapon answers his GUN with "not equipped" every round. */
		if (demons != NULL)
			drvSetStartEquip(i);
	}
	if (path->room) drvMakeStockRoom();
	for (s32 k = 0, chr; k < PATH_STOCK && path->stock[k] >= 0 && (chr = gameFindStockSpace()) >= 0; k++)
		gameCreateDemon(chr, path->stock[k]);
	if (path->item >= 0)
		gameAddItem(path->item, 1);
	if (path->align != 0) gameSetAlign(JOIN_HERO, path->align);
	drvSetPathBits(path);
}

/* Logs `- party macca value=N` or `- party buy item=I count=C price=P`. */
static void drvLogParty(const char *word, s32 value, s32 count, s32 price) {
	char *p = drvAppendStr(drv.line, "- party ");
	p = drvAppendStr(p, word);
	p = drvAppendField(p, count > 0 ? "item" : "value", value);
	if (count > 0) {
		p = drvAppendField(p, "count", count);
		p = drvAppendField(p, "price", price);
	}
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* The hero a player brings to a boss whose first fight a new game's hero loses: PARTY's level, its level-up points
   placed as a fighter does, and its gear; the COMP and its stock, while the stock has room; macca for one summon of
   each stock demon and the cure items, which the party then buys. */
static void drvSetBossHero(const drvBossParty_t *party) {
	s32 i, chr, macca = 0;
	for (i = 0; i < EQUIP_SLOTS; i++)
		if (party->equip[i] >= 0)
			gameSetEquip(JOIN_HERO, i, party->equip[i]);
	drvSpendFighterPoints(party->level);
	drvSetHeroLevel(party->level);
	gameSetEventBit(EVENT_BIT_COMP);
	for (i = 0; i < BOSS_PARTY_STOCK && party->stock[i] >= 0 && (chr = gameFindStockSpace()) >= 0; i++) {
		gameCreateDemon(chr, party->stock[i]);
		macca += gameGetLevel(chr) * SUMMON_MACCA_PER_LEVEL;
	}
	for (i = 0; i < CURE_COUNT; i++)
		macca += drvCures[i].price * BOSS_CURE_COUNT;
	PARTY_MACCA += macca;
	drvLogParty("macca", macca, 0, 0);
	for (i = 0; i < CURE_COUNT; i++) {
		gameAddItem(drvCures[i].item, BOSS_CURE_COUNT);
		PARTY_MACCA -= drvCures[i].price * BOSS_CURE_COUNT;
		drvLogParty("buy", drvCures[i].item, BOSS_CURE_COUNT, drvCures[i].price);
	}
}

/* True when the square behind the player is one he can have walked in from: no wall, and not a link or warp pad,
   whose entry moves him on. */
static bool drvIsBackSideOpen(u8 *work) {
	const s16 *pos = (const s16 *)(work + DNG_POS);
	s16 back[4] = {pos[0], pos[1], pos[2], pos[3]};
	s32 cell;
	switch ((back[DNG_POS_DIR / 2] >> 10) & 3) {
	case 0: back[DNG_POS_Z / 2]++; break;
	case 1: back[DNG_POS_X / 2]--; break;
	case 2: back[DNG_POS_Z / 2]--; break;
	default: back[DNG_POS_X / 2]++; break;
	}
	if (gameCheckMove(DNG_MOVE_BACK, work) == DNG_MOVE_WALL)
		return false;
	cell = gameGetCell(back, work) & DNG_CELL_KIND;
	return cell != DNG_CELL_LINK && cell != DNG_CELL_WARP && cell != DNG_CELL_WARP_ALT;
}

/* When an event on a dungeon square ends, dngSleepEventProc moves the player to the square behind him: a turn and a
   step, or on a push back square a move with no wall check. The game reaches the square only by walking in, so the
   player faces as if he had: the first of the location's facing, its reverse and the side turns whose back side
   drvIsBackSideOpen accepts. */
static void drvFaceFromOpenSide(u8 *work) {
	static const s16 turns[] = {0, 2048, 1024, 3072};
	s16 *dir = (s16 *)(work + DNG_POS + DNG_POS_DIR);
	s16 start = *dir;
	u32 i;
	for (i = 0; i < sizeof(turns) / sizeof(turns[0]); i++) {
		*dir = (s16)((start + turns[i]) & 4095);
		if (!drvIsBackSideOpen(work))
			continue;
		if (i == 0)
			return;
		*(s16 *)(work + DNG_DEST + DNG_POS_DIR) = *dir;
		*(s16 *)(work + DNG_CAM_DIR) = *dir;
		gameBuildView(*dir >> 10, work);
		return;
	}
	*dir = start;
}

/* Starts an event or boss item's procedure; false while the field cannot take it yet. In a dungeon it starts as a
   step event does, through dngEventStartProc, so the field sleeps until the event ends: a field left in dngMainProc
   takes the pad meant for the event's menus, walks onto the square's own step event and starts a second event over
   the first. */
static bool drvStartEvent(s32 file, s32 proc) {
	u8 *work = DNG_WORK;
	gameTask_t *task;
	if (SCENE_STATE[SCENE_CURRENT] != SCENE_DUNGEON || work == NULL) {
		gameStartEvent(file, proc, 0);
		return true;
	}
	task = *(gameTask_t **)(work + DNG_TASK);
	if (task == NULL || task->func != ADDR_dngMainProc || *(s16 *)(work + DNG_EVENT_BUSY) != 0)
		return false;
	drvFaceFromOpenSide(work);
	*(u32 *)(work + DNG_EVENT_FILE) = (u32)file;
	*(u32 *)(work + DNG_EVENT_PROC) = (u32)proc;
	*(u32 *)(work + DNG_EVENT_RETURN) = task->func;
	task->func = ADDR_dngEventStartProc;
	return true;
}

/* The record in party slot SLOT, -1 for none. Read directly: D1PartyOrderGet is in the battle overlay. */
static s16 drvGetPartySlot(s32 slot) {
	return *(const s16 *)(PARTY_RECORDS + PARTY_ORDER + slot * 2);
}

/* Makes the item's entry when the game is ready for it; true once made. */
/* The member item ITEM is used on: the hero for an item only humans take, else the first demon of the party (the
   hero when there is none); -1 for an item that takes no member. */
static s32 drvGetUseTarget(s32 item) {
	u8 par[4] = {0, 0, 0, 0};
	s32 slot, chr;
	gameGetItemParam(item, ITEM_PAR_TARGET, par);
	if (par[0] == ITEM_TARGET_HUMAN) return JOIN_HERO;
	if (par[0] != ITEM_TARGET_ALLY && par[0] != ITEM_TARGET_CURE) return -1;
	for (slot = 0; slot < PARTY_SLOTS; slot++)
		if ((chr = drvGetPartySlot(slot)) >= CHR_DEMON_FIRST) return chr;
	return JOIN_HERO;
}

/* Campitem, battleitem: gives the target the state a player uses ITEM on (the status it cures, dying or dead for a
   revive, half HP and no MP for a heal; no MP in the party for the magic pot) and records the carried count. */
static void drvStartUse(const drvItem_t *item) {
	u8 par[4] = {0, 0, 0, 0};
	s32 target = drvGetUseTarget(item->args[0]), slot, chr;
	char *p;
	gameGetItemParam(item->args[0], ITEM_PAR_EFFECT, par);
	if (par[0] == ITEM_EFFECT_MAGIC_POT)
		for (slot = 0; slot < PARTY_SLOTS; slot++)
			if ((chr = drvGetPartySlot(slot)) >= 0) gameSetMp(chr, 0);
	if (target >= 0) {
		switch (par[0]) {
		case ITEM_EFFECT_DIS_POISON: gameSetStatus(target, STATUS_POISON); break;
		case ITEM_EFFECT_DIS_PARALYZE: gameSetStatus(target, STATUS_PARALYZE); break;
		case ITEM_EFFECT_DIS_STONE: gameSetStatus(target, STATUS_STONE); break;
		case ITEM_EFFECT_KINTAN:
			gameSetHp(target, 0);
			gameSetStatus(target, STATUS_DYING);
			break;
		case ITEM_EFFECT_REVIVE:
			gameSetHp(target, 0);
			gameSetStatus(target, STATUS_DEAD_ONLY);
			break;
		default:
			if (target == JOIN_HERO) break;
			gameSetHp(target, (s16)(gameGetHpMax(target) / 2 + 1));
			gameSetMp(target, 0);
			if (par[0] == ITEM_EFFECT_SOMA) gameSetStatus(target, STATUS_POISON);
			break;
		}
		/* A player never sees a dead, dying or stone member in the front row with a live one behind: the game
		   swaps them after the action that put it there, and else does so after the first action of the round. */
		gameUpdatePartyOrder();
	}
	drv.useTarget = target;
	drv.useCount = gameGetItemCount(item->args[0]);
	drv.useDone = false;
	drv.useBattles = 1;
	p = drvAppendStr(drv.line, "- use target");
	p = drvAppendField(p, "item", item->args[0]);
	p = drvAppendField(p, "effect", par[0]);
	p = drvAppendField(p, "chr", target);
	p = drvAppendField(p, "status", target >= 0 ? gameGetStatus(target) : 0);
	p = drvAppendField(p, "count", drv.useCount);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

static bool drvEnterItem(void) {
	const drvItem_t *item = &drv.item;
	u8 *menu;
	switch (item->kind) {
	case ITEM_TITLE:
		return drvGetTitleMenu() != NULL;
	case ITEM_NEWGAME:
		menu = drvGetTitleMenu();
		if (menu == NULL)
			return false;
		*(s16 *)(menu + TITLE_INNER_RESULT) = (s16)item->args[0];
		return true;
	case ITEM_MAP2D:
	case ITEM_MAP3D:
	case ITEM_WARP:
	case ITEM_ROOMS:
	case ITEM_FIELD:
		/* The camp outlives a scene change, and its windows and the new field's would run at once: the pad backs
		   out of it first. */
		if (!drvReachGame() || drvIsCampRunning())
			return false;
		return drvRequestLocation();
	case ITEM_BOSS: {
		const drvBoss_t *b = &drvBosses[item->args[0]];
		if (!drvReachScene() || drvIsCampRunning()) return false;
		if (drvIsEventRunning() && !drvStopEvent()) return false;
		/* A dungeon event starts on a later frame (dngEventStartProc): a retry must not fill the party again, a
		   second join puts the hero in twice and leaves the earlier summoned demons out of the party. */
		if (!drv.pathSetUp) {
			drvSetupPath(&b->path, b->party.level != 0 ? b->party.demons : BATTLE_PARTY);
			if (b->party.level != 0)
				drvSetBossHero(&b->party);
			drv.pathSetUp = true;
		}
		if (!drvStartEvent(b->file, b->proc)) return false;
		drv.idleSince = drv.frames;
		return true;
	}
	case ITEM_EVENT: {
		/* Commands that use an overlay (battles, shops, pictures) call into it without loading it: the event that
		   leads to the procedure loaded it (op 74). The battle overlay unless catalog_tables.h names another. */
		s32 file, proc, overlay;
		u8 *work = EVENT_WORK;
		drvGetEventStart(item, &file, &proc);
		overlay = drvGetEventOverlay(file, proc);
		if (!drvReachScene() || drvIsEventRunning() || drvIsCampRunning())
			return false;
		/* Overlays 4-6 load their data file with each op 74 (a shop's, the heal's), and the menu op frees it. Their
		   load waits for the file queue: after an event the field reloads the battle overlay, and a request made
		   while that runs finds overlay 4 still in the slot and loads nothing. */
		if (overlay >= OVERLAY_SHOP && !gameIsFileIdle())
			return false;
		if ((drv.overlay != overlay || overlay >= OVERLAY_SHOP) && !drv.overlayRequested) {
			/* op 74 picks the data file by the event file; evtStart keeps a loaded script with the same file id */
			s16 loadedFile = *(s16 *)(work + EVENT_WORK_FILE);
			*(s16 *)(work + EVENT_WORK_FILE) = (s16)file;
			*(s32 *)(work + EVENT_WORK_ARGS) = overlay;
			gameLoadEventOverlay(work);
			*(s16 *)(work + EVENT_WORK_FILE) = loadedFile;
			drv.overlayRequested = true;
			return false;
		}
		if (drv.overlay != overlay)
			return false;
		/* The same retry guard as the boss item. */
		if (!drv.pathSetUp) {
			if (drv.branch != NULL) {
				drvSetupPath(&drv.branch->path, drvHasBattles(&drv.branch->path) ? BATTLE_PARTY : NULL);
				drvRaiseHero(&drv.branch->path, drvHasBattles(&drv.branch->path));
			} else if (drv.caller == NULL) {
				drvAddHeroIfNoParty();
			} else {
				bool battles = drvHasBattles(&drv.caller->path) || drv.caller->battle;
				drvSetupPath(&drv.caller->path, battles ? BATTLE_PARTY : NULL);
				drvRaiseHero(&drv.caller->path, battles);
			}
			drv.pathSetUp = true;
		}
		return drvStartEvent(file, proc);
	}
	case ITEM_CAMP_ITEM:
		if (!drvReachScene() || drvIsEventRunning() || drvIsCampRunning() || drvGetFieldMode() != FIELD_MODE_NONE)
			return false;
		drvStartUse(item);
		drv.campListed = false;
		drv.campTargeted = false;
		return true;
	case ITEM_BATTLE_ITEM:
	case ITEM_CMD:
		if (!drvReachScene() || drvIsEventRunning() || drvGetFieldMode() != FIELD_MODE_NONE)
			return false;
		drvFillParty(item, 1);
		if (item->kind == ITEM_BATTLE_ITEM)
			drvStartUse(item);
		gameClearEventBit(EVENT_BIT_NO_ENCOUNT);
		gameSetEncountRate(ENCOUNT_RATE_MAX);
		drv.cmdRowLogged = false;
		return true;
	case ITEM_BATTLE:
	case ITEM_TALK:
		if (!drvReachScene() || drvIsEventRunning() || drvGetFieldMode() != FIELD_MODE_NONE)
			return false;
		if (item->kind == ITEM_TALK) {
			drvAddHeroIfNoParty();
			drvSpreadHeroPoints(drv.talk->level);
			drvSetHeroLevel(drv.talk->level);
		} else {
			drvFillParty(item, 0);
		}
		gameClearEventBit(EVENT_BIT_NO_ENCOUNT);
		gameSetEncountRate(ENCOUNT_RATE_MAX);
		return true;
	case ITEM_SAVE:
		/* The field menu's SAVE opens only on the idle field: no event, no field menu or talk window, pads enabled,
		   and the field would take a menu press (a map's entry event still pending starts beside the save). */
		if (!drvReachScene() || drvIsEventRunning() || drvGetFieldMode() != FIELD_MODE_NONE ||
		    PAD_STATE[PAD_STATE_ENABLED] == 0 || !drvIsFieldIdle())
			return false;
		/* The save data needs at least the hero. */
		drvAddHeroIfNoParty();
		drv.saveTask = gameCreateSave((u16)item->args[0], 0, SAVE_TASK_PRIO);
		return true;
	case ITEM_LOAD:
		drv.loadPressed = false;
		drv.loadScreen = false;
		drv.loadInGame = drvGetBootState() == BOOT_GAME;
		if (!drv.loadInGame)
			return drvGetTitleWork() != NULL;
		/* The system menu opens on START only on the idle field. */
		return drvReachScene() && !drvIsEventRunning() && drvGetFieldMode() == FIELD_MODE_NONE &&
		       PAD_STATE[PAD_STATE_ENABLED] != 0 && drvIsFieldIdle();
	case ITEM_OPTIONS:
		if (!drvReachScene() || drvIsEventRunning() || drvGetFieldMode() != FIELD_MODE_NONE)
			return false;
		drvAddHeroIfNoParty();
		return true;
	default:
		return true;
	}
}

/* Boss: true while a battle runs; counts each one that starts. */
static bool drvCountFight(void) {
	bool running = (drv.ovlLoaded & (1u << OVERLAY_BATTLE)) && BATTLE_ENCOUNT_STATE == BATTLE_ENCOUNT_RUN;
	if (running && !drv.inFight) drv.fights++;
	drv.inFight = running;
	return running;
}

/* True once the state the item entered has started. */
static bool drvIsItemStarted(void) {
	const drvItem_t *item = &drv.item;
	u8 *work;
	gameTask_t *main;
	switch (item->kind) {
	case ITEM_TITLE:
		return true;
	case ITEM_NEWGAME:
		return drvIsSceneUp(SCENE_DREAM1) && drvGetBootState() == BOOT_GAME;
	case ITEM_LOAD:
		if (drv.loadInGame)
			return drv.loadScreen && drvGetFieldMode() == FIELD_MODE_NONE && drvIsFieldIdle();
		return drvGetBootState() == BOOT_GAME && drvIsSceneUp((gameSceneKind_t)SCENE_STATE[SCENE_CURRENT]);
	case ITEM_INGAME:
		return drvGetBootState() == BOOT_GAME && drvIsSceneUp((gameSceneKind_t)SCENE_STATE[SCENE_CURRENT]);
	case ITEM_MAP2D:
	case ITEM_MAP3D:
	case ITEM_WARP:
	case ITEM_ROOMS:
	case ITEM_FIELD:
		return drvIsSceneUp(drv.location.kind) && SCENE_LOCATION->map == drv.location.map && !drvIsEventRunning() && drvGetFieldMode() == FIELD_MODE_NONE;
	case ITEM_EVENT:
		work = EVENT_WORK;
		return *(u32 *)(work + EVENT_STATE) >= 32 && *(u32 *)(work + EVENT_STATE) != EVENT_IDLE;
	case ITEM_BOSS: {
		/* A fight against another enemy group is one the path wins first (the pad presses fight it). */
		const drvBoss_t *b = &drvBosses[item->args[0]];
		main = BATTLE_MAIN_TASK;
		if (!drvCountFight() || main == NULL || main->work == NULL) return false;
		drv.lastState = *(s16 *)(main->work + BTL_STATE);
		if (drv.lastState < BTL_STATE_COMMAND) return false;
		drv.enemy = gameGetEnemyDemon(0);
		return !b->found || drv.enemy == b->demon;
	}
	case ITEM_BATTLE_ITEM:
	case ITEM_BATTLE:
	case ITEM_CMD:
		main = drvGetBattleMain();
		if (main == NULL || main->work == NULL)
			return false;
		drv.lastState = *(s16 *)(main->work + BTL_STATE);
		return drv.lastState >= BTL_STATE_COMMAND;
	case ITEM_TALK:
		return drv.talkWork != NULL;
	case ITEM_OPTIONS:
		if (drvGetTaskWork(ADDR_cfgProc) == NULL)
			return false;
		drv.optionsLast = drv.frames;
		return true;
	default:
		return true;
	}
}

/* True when the entered state has ended by itself. */
static bool drvIsItemEnded(void) {
	const drvItem_t *item = &drv.item;
	gameTask_t *main;
	switch (item->kind) {
	case ITEM_TITLE:
		return drvGetTitleWork() == NULL || drvGetTitleWork()[TITLE_STATE] != TITLE_MENU;
	case ITEM_NEWGAME:
	case ITEM_LOAD:
		return drvGetBootState() != BOOT_GAME;
	case ITEM_MAP2D:
	case ITEM_MAP3D:
	case ITEM_WARP:
	case ITEM_FIELD:
		return SCENE_STATE[SCENE_CURRENT] != drv.location.kind || SCENE_LOCATION->map != drv.location.map;
	case ITEM_EVENT:
		return !drvIsEventRunning();
	case ITEM_ROOMS:
		return drv.rooms.done || drvGetBootState() != BOOT_GAME;
	case ITEM_BOSS:
		/* After the fight the event goes on (win or lose procedure); a game over leaves the game. The field menu
		   counts as the field: a confirm press as the event ends can open it. */
		return (!drvIsEventRunning() && drvGetFieldMode() != FIELD_MODE_BATTLE && drvGetFieldMode() != FIELD_MODE_EVENT) ||
		       drvGetBootState() != BOOT_GAME;
	case ITEM_BATTLE_ITEM:
	case ITEM_BATTLE:
	case ITEM_CMD:
		/* Auto: the end is the reward paid, after the messages that wait for a button at the standard and fast speeds. */
		if (drv.item.autoFight)
			return PARTY_HERO_EXP != drv.expStart || drvGetBootState() != BOOT_GAME;
		/* The field mode ends after the result, the fade-in and the field redraw; a game over leaves the game. */
		main = drvGetBattleMain();
		if (main != NULL && main->work != NULL)
			drv.lastState = *(s16 *)(main->work + BTL_STATE);
		return drvGetFieldMode() == FIELD_MODE_NONE || drvGetBootState() != BOOT_GAME;
	case ITEM_CAMP_ITEM:
		return drv.useDone && !drvIsCampRunning() && drvGetFieldMode() == FIELD_MODE_NONE;
	case ITEM_SAVE:
		return drv.saveTask != NULL && gameIsSaveDone(drv.saveTask->work) != 0;
	case ITEM_OPTIONS:
		return *drv.optionsNext == '\0' && drv.frames - drv.optionsLast >= OPTIONS_SETTLE;
	case ITEM_TALK:
		/* After the script BattleTalk carries out its outcome (a recruit, a gift, the demon leaving or attacking):
		   done when the battle is back at command input or over; a game over leaves the game. */
		main = drvGetBattleMain();
		if (main == NULL || main->work == NULL || drvGetBootState() != BOOT_GAME)
			return true;
		drv.lastState = *(s16 *)(main->work + BTL_STATE);
		return drv.lastState == BTL_STATE_COMMAND;
	default:
		return false;
	}
}

/* Requests the end at the budget; false when the state has no end request (the title menu stays). */
static bool drvRequestEnd(void) {
	switch (drv.item.kind) {
	case ITEM_NEWGAME:
	case ITEM_LOAD:
		gameReturnToTitle(NULL);
		return true;
	case ITEM_EVENT:
		if (!drvCloseEventMenu())
			drvStopEvent();
		return true;
	case ITEM_BOSS:
	case ITEM_BATTLE_ITEM:
	case ITEM_BATTLE:
	case ITEM_CMD:
		drv.fight = true;
		return !drv.item.autoFight; /* an auto battle ends at the budget */
	default:
		return false;
	}
}

/* True once the end request has taken effect. */
static bool drvIsEndDone(void) {
	switch (drv.item.kind) {
	case ITEM_NEWGAME:
	case ITEM_LOAD:
		return drvGetTitleWork() != NULL;
	default:
		return drvIsItemEnded();
	}
}

static void drvLogResult(const char *status) {
	const char *word = status;
	if (drv.saveMissed && drvMatchWord(&word, "ok")) status = "missed";
	drv.saveMissed = false;
	drvSendTag(&drv.tag, "result");
	drvLogItem(&drv.item, status);
}

static void drvSetPhase(drvPhase_t phase) {
	drv.phase = phase;
	drv.phaseStart = drv.frames;
}

/* True while the event runs the code of the item's procedure (the caller entry's pc range). */
static bool drvIsEventInCaller(void) {
	u8 *ev = EVENT_WORK;
	u16 pc;
	if (ev == NULL || *(s16 *)(ev + EVENT_WORK_FILE) != drv.caller->file)
		return false;
	pc = *(u16 *)(ev + EVENT_PC);
	return pc >= drv.caller->pcStart && pc < drv.caller->pcEnd;
}

/* Event item with a caller target: the event has not yet passed the command the path leads to (a code_t animation
   that runs over many frames). */
static bool drvIsEventBeforeTarget(void) {
	u8 *ev = EVENT_WORK;
	u16 pc;
	if (drv.caller->pcTarget <= drv.caller->pcStart || !drvIsEventRunning() ||
	    *(s16 *)(ev + EVENT_WORK_FILE) != drv.caller->file)
		return false;
	pc = *(u16 *)(ev + EVENT_PC);
	return pc >= drv.caller->pcStart && pc <= drv.caller->pcTarget;
}

/* Save, options and talk end by themselves: ok when they do, stuck at the budget when they do not. */
/* Fusion item: the cathedral ended without the fusion its row asks for. */
static bool drvIsFusionMissed(void) {
	return drv.fusion.row >= 0 && drv.fusion.row != UNI_TOP_LEAVE && !drv.fusion.fused;
}

/* Shop item: the event ended before the shop bought each row and sold its plan. */
static bool drvIsShopMissed(void) {
	return drv.shop.on && !(drv.shop.buysDone && drv.shop.sellsDone);
}

/* Rag's trades: each gem for its item, the first gem again (its item now 99, no room); spirit 0, spirit 0 again (an
   ally already, ragStepSpiritHaveAlly), then spirits 1-7, which fill the COMP stock (D1CPStockMaxGet) and find no room. */
static const s8 drvRagSpirits[] = {0, 0, 1, 2, 3, 4, 5, 6, 7};
#define RAG_ITEM_TRADES (RAG_GEMS + 1)
#define RAG_TRADES (RAG_ITEM_TRADES + (s32)sizeof(drvRagSpirits))

static bool drvIsRagMissed(void) {
	return drv.rag.on && drv.rag.entry < RAG_TRADES;
}

static bool drvIsEndOk(void) {
	return drv.item.kind == ITEM_SAVE || drv.item.kind == ITEM_OPTIONS || drv.item.kind == ITEM_TALK ||
	       drv.item.kind == ITEM_CMD || drv.item.kind == ITEM_CAMP_ITEM || drv.item.kind == ITEM_BATTLE_ITEM ||
	       (drv.item.kind == ITEM_ROOMS && drv.rooms.done) ||
	       (drv.fusion.row >= 0 && !drvIsFusionMissed()) || (drv.shop.on && !drvIsShopMissed()) ||
	       (drv.rag.on && !drvIsRagMissed());
}

/* Answers item: the item's procedure ended before its last answered window opened. Campitem, battleitem: the item
   was not used (its count did not drop). */
static bool drvIsAnswersMissed(void) {
	if (drv.item.kind == ITEM_BATTLE_ITEM)
		return !drv.useDone;
	if (drv.item.kind == ITEM_CAMP_ITEM)
		return gameGetItemCount(drv.item.args[0]) >= drv.useCount;
	return drv.answers[0] != '\0' && drv.answered < (s32)drvStrLen(drv.answers);
}

static void drvLogState(void);
static void drvAppendQueue(const char *words);

/* Kills the save screen task once it has ended, as the terminal's save step (termStepSave) does: a task left
   running keeps its message window, which the next scene's data overwrites. */
static void drvCloseSave(void) {
	if (drv.item.kind != ITEM_SAVE || drv.saveTask == NULL)
		return;
	gameKillTask(drv.saveTask);
	drv.saveTask = NULL;
}

/* Battleitem: logs `- battleitem retry battle=N result=R frame=F` when a battle ends with the item unused. */
static void drvLogBattleItemRetry(void) {
	char *p = drvAppendStr(drv.line, "- battleitem retry");
	p = drvAppendField(p, "battle", drv.useBattles + 1);
	p = drvAppendField(p, "result", BATTLE_RESULT);
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Runs one frame of a scene item; true when it has logged its result. */
static bool drvRunSceneItem(void) {
	u32 elapsed = drv.frames - drv.itemStart;
	const drvPath_t *path = drvGetPath();
	if (drvTracksReach() && drv.reached < 0 &&
	    (drv.procEntered || (drv.caller != NULL && drvIsEventRunning() && drvIsEventInCaller()))) {
		drv.reached = (s32)elapsed;
		/* The budget counts from the procedure, not from its caller. */
		if (drv.phase == PHASE_RUN)
			drv.phaseStart = drv.frames;
	}
	if (drvGetSetupPath() != NULL && drv.phase >= PHASE_ENTERED &&
	    drvIsSceneUp((gameSceneKind_t)SCENE_STATE[SCENE_CURRENT]) &&
	    (SCENE_STATE[SCENE_CURRENT] != drv.bitsScene || SCENE_LOCATION->map != drv.bitsMap))
		drvSetPathBits(drvGetSetupPath());
	if (path != NULL && drv.item.kind == ITEM_EVENT)
		drvCountFight();
	switch (drv.phase) {
	case PHASE_NONE:
	case PHASE_ENTER:
		if (drvEnterItem()) {
			drvSetPhase(PHASE_ENTERED);
			return false;
		}
		break;
	case PHASE_ENTERED:
		if (drv.item.kind == ITEM_BOSS && drvIsEventRunning())
			drv.idleSince = drv.frames;
		if (drv.item.kind == ITEM_BOSS && drv.frames - drv.idleSince > BOSS_EVENT_GRACE && !drvIsItemStarted()) {
			drvLogResult("early");
			return true;
		}
		/* Load with no file: the title menu answers the row with its no-file message (ttlScreenHasSave 0). */
		if (drv.item.kind == ITEM_LOAD && drv.loadPressed && drvIsTitleNoFile()) {
			char *p = drvAppendStr(drv.line, "- load no file");
			p = drvAppendField(p, "row", drv.item.args[1]);
			p = drvAppendField(p, "frame", (s32)drv.frames);
			*p++ = '\n';
			*p = '\0';
			drvLogWrite(drv.line);
			drvLogResult("ok");
			return true;
		}
		if (drvIsItemStarted()) {
			drv.entered = elapsed;
			if (drv.item.kind == ITEM_LOAD || drv.item.kind == ITEM_INGAME)
				drvLogState();
			/* A load in game ends on the loaded field, which the next items play on. */
			if ((drv.item.kind == ITEM_LOAD && drv.loadInGame) || drv.item.kind == ITEM_INGAME) {
				drvLogResult("ok");
				return true;
			}
			if (drv.item.autoFight)
				drv.expStart = PARTY_HERO_EXP;
			drvSendTag(&drv.tag, drvGetKindName(drv.item.kind));
			drvSetPhase(PHASE_RUN);
			return false;
		}
		/* An encounter that opens with the enemy's turn can end in a game over before TALK or the command menu:
		   the player starts a new game and walks to the encounter again. */
		if ((drv.item.kind == ITEM_TALK || drv.item.kind == ITEM_BATTLE || drv.item.kind == ITEM_CMD ||
		     drv.item.kind == ITEM_BATTLE_ITEM) &&
		    drvGetBootState() != BOOT_GAME) {
			drv.sceneRequested = false;
			drv.talkBlocksScene = false;
			drvSetPhase(PHASE_ENTER);
		}
		break;
	case PHASE_RUN:
		/* Battleitem: the count drops when the item is used; the win's drops (Magic Stone) can raise it again. */
		if (drv.item.kind == ITEM_BATTLE_ITEM && gameGetItemCount(drv.item.args[0]) < drv.useCount)
			drv.useDone = true;
		/* Battleitem: a battle that ends before the hero's turn (the enemies flee or fall) leaves the item unused; the
		   player walks into the next encounter. */
		if (drv.item.kind == ITEM_BATTLE_ITEM && !drv.useDone && drvGetBootState() == BOOT_GAME && drvIsItemEnded() &&
		    BATTLE_RESULT != BATTLE_RESULT_LOST && drv.useBattles < BATTLE_ITEM_ENCOUNTERS_MAX) {
			drvLogBattleItemRetry();
			drv.useBattles++;
			gameClearEventBit(EVENT_BIT_NO_ENCOUNT);
			gameSetEncountRate(ENCOUNT_RATE_MAX);
			drvSetPhase(PHASE_ENTERED);
			return false;
		}
		/* The save screen ends by itself; at the budget it is stuck. */
		if (drvIsItemEnded()) {
			const char *result = drvIsAnswersMissed() || drvIsFusionMissed() || drvIsShopMissed() || drvIsRagMissed() ? "missed"
			                     : drvIsEndOk() || drv.answers[0] != '\0'     ? "ok"
			                                                                 : "early";
			/* A talk that leaves its battle running (the demon attacks) fights it to its end first. */
			if (drv.item.kind == ITEM_TALK && drvGetFieldMode() == FIELD_MODE_BATTLE && drvGetBootState() == BOOT_GAME) {
				drv.fight = true;
				drv.fightResult = result;
				drvSetPhase(PHASE_END);
				return false;
			}
			drvCloseSave();
			drvLogResult(result);
			return true;
		}
		/* The card file is written on a worker in real time, so its frames do not count against the budget. */
		if (drv.item.kind == ITEM_SAVE && drvIsCardBusy()) {
			drv.phaseStart++;
			return false;
		}
		/* A procedure that starts its own battle runs to its end (the battle won): its frames do not count against
		   the budget. */
		if (drv.item.kind == ITEM_EVENT && drv.caller != NULL && drv.caller->battle && drv.reached >= 0 &&
		    (drvCountFight() || drvIsEventInCaller()) && elapsed < FIGHT_WAIT_MAX) {
			drv.phaseStart++;
			return false;
		}
		/* Nor do those before the event passes the procedure's target command. */
		if (drv.item.kind == ITEM_EVENT && drv.caller != NULL && drv.reached >= 0 && drvIsEventBeforeTarget() &&
		    elapsed < FIGHT_WAIT_MAX) {
			drv.phaseStart++;
			return false;
		}
		if (drv.frames - drv.phaseStart < drv.budget)
			return false;
		if (drvTracksReach() && drv.reached < 0 && drv.frames - drv.phaseStart < CALLER_WAIT_MAX)
			return false;
		if (drv.item.kind == ITEM_TALK && drvGetFieldMode() == FIELD_MODE_BATTLE) {
			drv.fight = true;
			drv.fightResult = "stuck";
		} else if (!drvRequestEnd()) {
			drvCloseSave();
			drvLogResult(drvIsAnswersMissed() ? "missed" : drvIsEndOk() || drv.fusion.row >= 0 || drv.shop.on || drv.rag.on ? "stuck" : "ok");
			return true;
		}
		drvSetPhase(PHASE_END);
		return false;
	case PHASE_END:
		if (drv.fightResult != NULL ? drvGetFieldMode() != FIELD_MODE_BATTLE || drvGetBootState() != BOOT_GAME
		                            : drvIsEndDone()) {
			drvLogResult(drv.fightResult != NULL                       ? drv.fightResult
			             : drvIsShopMissed() || drvIsRagMissed()       ? "stuck"
			             : drv.item.kind == ITEM_BATTLE_ITEM && drvIsAnswersMissed() ? "missed"
			                                                           : "ok");
			return true;
		}
		if (drv.item.kind == ITEM_EVENT && drv.frames - drv.phaseStart >= EVENT_END_WAIT && drvIsEventRunning())
			drvStopEvent();
		/* A boss event may go on to further fights (Pisaca, then Beikoku); the end wait counts from the last fight's
		   end. */
		if (drv.item.kind == ITEM_BOSS && drvCountFight() && elapsed < FIGHT_WAIT_MAX)
			drv.phaseStart = drv.frames;
		if (drv.frames - drv.phaseStart < (drv.item.kind == ITEM_BOSS ? END_WAIT_BOSS : END_WAIT_MAX))
			return false;
		/* The fight goes on until the encounter ends; one that never does ends the run, not just the item. */
		if (drvIsEncounterItem() && drvGetFieldMode() == FIELD_MODE_BATTLE) {
			if (drv.frames - drv.phaseStart < BATTLE_END_WAIT_MAX)
				return false;
			drvLogResult("stuck");
			drvFinish();
			return true;
		}
		drvLogResult("stuck");
		return true;
	}
	if (elapsed < drv.budget + ENTER_WAIT_MAX)
		return false;
	/* Boss: the trigger event and its fights before the boss's (the Zombie Cops before Lemures) run on. */
	if (drv.item.kind == ITEM_BOSS && drv.phase == PHASE_ENTERED && (drvCountFight() || drvIsEventRunning()) &&
	    elapsed < FIGHT_WAIT_MAX)
		return false;
	/* An encounter that started but never reached command input is fought to its end. */
	if (drvIsEncounterItem() && drvGetFieldMode() == FIELD_MODE_BATTLE) {
		drv.fight = true;
		drv.fightResult = "stuck";
		drvSetPhase(PHASE_END);
		return false;
	}
	drvLogResult("stuck");
	return true;
}

/* Reads the player of the running field; false when no dungeon or 2D map is up. */
static bool drvGetPlayer(drvPlayer_t *player) {
	s32 scene = SCENE_STATE[SCENE_CURRENT];
	u8 *work;
	gameTask_t *task;
	if (!drvIsSceneUp((gameSceneKind_t)scene))
		return false;
	player->scene = scene;
	player->map = SCENE_LOCATION->map;
	if (scene == SCENE_DUNGEON) {
		work = DNG_WORK;
		if (work == NULL)
			return false;
		task = *(gameTask_t **)(work + DNG_TASK);
		player->x = *(s16 *)(work + DNG_POS + DNG_POS_X);
		player->y = *(s16 *)(work + DNG_POS + DNG_POS_Z);
		player->dir = *(s16 *)(work + DNG_POS + DNG_POS_DIR);
		player->steps = *(u32 *)(work + DNG_MOON_STEPS);
		player->bumping = *(s16 *)(work + DNG_SLIDE_KIND) != 0;
		player->idle = task != NULL && task->func == ADDR_dngMainProc &&
		               player->x == *(s16 *)(work + DNG_DEST + DNG_POS_X) &&
		               player->y == *(s16 *)(work + DNG_DEST + DNG_POS_Z) &&
		               player->dir == *(s16 *)(work + DNG_DEST + DNG_POS_DIR) &&
		               *(s16 *)(work + DNG_MOVE_STATE) == 0 && *(s16 *)(work + DNG_SLIDE_KIND) == 0;
		return true;
	}
	if (scene == SCENE_MAP2D) {
		work = M2D_WORK;
		if (work == NULL)
			return false;
		task = *(gameTask_t **)(work + M2D_TASK);
		player->x = *(s16 *)(work + M2D_ABS_X);
		player->y = *(s16 *)(work + M2D_ABS_Y);
		player->dir = *(s16 *)(work + M2D_DIR);
		player->steps = *(u32 *)(work + M2D_STEP_COUNT);
		player->bumping = false;
		player->idle = task != NULL && task->func == ADDR_FieldMapProc && *(s16 *)(work + M2D_SCROLL_COUNT) == -1;
		return true;
	}
	return false;
}

/* Walk: once the field is idle, holds the buttons (drvGetPadButtons) until MOVES moves have ended, then ok when the
   player is idle. A move is a change of square, of facing in a dungeon, or a bump against a dungeon wall. Early when the scene or map changes, an
   event runs or a field mode starts (a step event, a door to another map, an encounter); timeout at the budget (a
   wall). Frames count from the frame before the first held one. */
static bool drvRunWalk(void) {
	drvPlayer_t now;
	bool field = drvGetPlayer(&now);
	bool calm = !drvIsEventRunning() && drvGetFieldMode() == FIELD_MODE_NONE;
	if (!drv.walking) {
		if (field && now.idle && calm) {
			drv.walking = true;
			drv.walkStart = drv.frames;
			drv.player = now;
		} else if (drv.frames - drv.itemStart >= drv.budget + ENTER_WAIT_MAX) {
			drvLogItem(&drv.item, "stuck");
			return true;
		}
		return false;
	}
	if (!field || now.scene != drv.player.scene || now.map != drv.player.map) {
		if (field)
			drv.player = now;
		drvLogItem(&drv.item, "early");
		return true;
	}
	if (now.x != drv.player.x || now.y != drv.player.y || (now.scene == SCENE_DUNGEON && now.dir != drv.player.dir) ||
	    (drv.player.bumping && !now.bumping)) {
		drv.walkMoves++;
		drv.walkTurn = drv.player.bumping && !now.bumping;
	}
	drv.player = now;
	if (!calm) {
		drvLogItem(&drv.item, "early");
		return true;
	}
	if (drv.walkMoves >= drv.item.args[1] && now.idle) {
		drvLogItem(&drv.item, "ok");
		return true;
	}
	if (drv.frames - drv.walkStart < drv.budget)
		return false;
	drvLogItem(&drv.item, "timeout");
	return true;
}

/* True when the waiting item has run its course; logs its result. */
/* End game opens only on the running field, never while a battle, an event or a game over's own return runs. */
static bool drvRunReturn(u32 elapsed) {
	if (drvGetBootState() != BOOT_GAME) {
		drvLogItem(&drv.item, "bad");
		return true;
	}
	if (!drvIsSceneUp((gameSceneKind_t)SCENE_STATE[SCENE_CURRENT]) || drvIsEventRunning() || drvGetFieldMode() != FIELD_MODE_NONE ||
	    PAD_STATE[PAD_STATE_ENABLED] == 0) {
		if (elapsed < RETURN_WAIT)
			return false;
		drvLogItem(&drv.item, "timeout");
		return true;
	}
	gameReturnToTitle(NULL);
	drvLogItem(&drv.item, "ok");
	return true;
}

static bool drvIsItemDone(void) {
	const drvItem_t *item = &drv.item;
	u32 elapsed = drv.frames - drv.itemStart;
	if (drvIsSceneItem(item->kind)) {
		if (!drvRunSceneItem())
			return false;
		drv.queue[0] = '\0';
		drv.queueNext = NULL;
		drv.answers[0] = '\0';
		drv.branch = NULL;
		drv.fusion.row = -1;
		drv.shop.on = false;
		drv.rag.on = false;
		return true;
	}
	switch (item->kind) {
	case ITEM_WAIT:
	case ITEM_HOLD:
		if (elapsed < (u32)(item->kind == ITEM_WAIT ? item->args[0] : item->args[1]))
			return false;
		drvLogItem(item, "ok");
		return true;
	case ITEM_WALK:
		return drvRunWalk();
	case ITEM_RETURN:
		return drvRunReturn(elapsed);
	case ITEM_KEYS:
		if (drv.keysLeft > 0 || *drv.optionsNext != '\0' || drv.frames - drv.optionsLast < OPTIONS_SETTLE)
			return false;
		drvLogItem(item, "ok");
		return true;
	case ITEM_WAITOVL:
		if (drv.ovlLoaded & (1u << item->args[0])) {
			drvLogItem(item, "ok");
			return true;
		}
		if (elapsed < (u32)item->args[1])
			return false;
		drvLogItem(item, "timeout");
		return true;
	default:
		return true;
	}
}

static void drvSetFieldItemLocation(const drvItem_t *item) {
	drvItem_t loc;
	s32 i;
	for (i = 0; i < 6; i++) loc.args[i] = 0;
	loc.argCount = 5;
	if (item->kind == ITEM_WARP) {
		const drvWarp_t *w = &drvWarps[item->args[0]];
		loc.args[0] = w->scene; loc.args[1] = w->map;
		loc.args[2] = w->x; loc.args[3] = w->y; loc.args[4] = w->dir;
	} else if (item->kind == ITEM_ROOMS) {
		drvStartRooms(item->args[0]);
		return;
	} else if (item->kind == ITEM_MAP2D) {
		const drvPlace2D_t *w = &drvPlace2D[item->args[0]];
		loc.args[0] = SCENE_MAP2D;
		loc.args[2] = w->x; loc.args[3] = w->y; loc.args[4] = w->dir;
	} else if (item->kind == ITEM_MAP3D) {
		loc.args[0] = SCENE_DUNGEON; loc.args[1] = drvPlaceMap[item->args[0]];
		loc.args[2] = item->args[1]; loc.args[3] = item->args[2]; loc.args[4] = item->args[3];
	} else if (item->kind == ITEM_BOSS) {
		const drvBoss_t *b = &drvBosses[item->args[0]];
		loc.args[0] = b->scene; loc.args[1] = b->map;
		loc.args[2] = b->x; loc.args[3] = b->y; loc.args[4] = b->dir;
	} else if (item->kind == ITEM_TALK) {
		loc.args[0] = SCENE_DUNGEON; loc.args[1] = drv.talk->map;
		loc.args[2] = drv.talk->x; loc.args[3] = drv.talk->y; loc.args[4] = drv.talk->dir;
	} else if (item->kind == ITEM_EVENT) {
		const drvEventLocation_t *e;
		s32 file, proc;
		drvGetEventStart(item, &file, &proc);
		e = drvFindEventLocation(file, proc);
		if (e == NULL)
			return;
		drv.background = e->background;
		loc.args[0] = e->scene; loc.args[1] = e->map;
		loc.args[2] = e->x; loc.args[3] = e->y; loc.args[4] = e->dir;
	}
	drvSetLocation(&loc);
}

/* Runs items until one waits for frames or the script ends. */
/* Makes the savestate or loadstate request once its frame has come or a card command waits for its sync. A movie
   request is made by driver_movie_pads, as movie frames are no driver frames. */
static void drvPostState(void) {
	if (drv.stateRequest == 0 || drv.frames < drv.stateAt || drv.stateWhen == STATE_AT_MOVIE ||
		(drv.stateWhen == STATE_AT_CARD && !drvIsCardBusy()))
		return;
	drvRequestState(drv.stateRequest);
	drv.stateRequest = 0;
}

/* At the frame start after a request: logs `- savestate taken`, `- loadstate loaded` (each with the `- state` line of
   the game as saved or loaded) or `- savestate refused` / `- loadstate refused`. */
static void drvLogStateResults(void) {
	static const char *const lines[STATE_COUNTS] = {"- savestate taken", "- loadstate loaded", "- state refused",
		"- state written"};
	s32 which;
	for (which = 0; which < STATE_COUNTS; which++) {
		s32 count = drvGetStateCount(which);
		char *p;
		if (count == drv.stateCounts[which])
			continue;
		drv.stateCounts[which] = count;
		p = drvAppendStr(drv.line, lines[which]);
		p = drvAppendField(p, "frame", (s32)drv.frames);
		*p++ = '\n';
		*p = '\0';
		drvLogWrite(drv.line);
		if (which == STATE_COUNT_TAKEN || which == STATE_COUNT_LOADED)
			drvLogState();
	}
}

/* When the quit prompt hides: `- quit prompt frames=N`, the frames it showed. */
static void drvLogQuit(void) {
	char *p;
	if (drvIsQuitShown()) {
		drv.quitShown++;
		return;
	}
	if (drv.quitShown == 0)
		return;
	p = drvAppendStr(drv.line, "- quit prompt");
	p = drvAppendField(p, "frames", drv.quitShown);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
	drv.quitShown = 0;
}

/* At the frame start after an autosave file write: `- autosave written`; when the indicator hides:
   `- autosave indicator frames=N`, the frames it showed. */
static void drvLogAutosave(void) {
	s32 writes = drvGetAutosaveWrites();
	char *p;
	if (drvIsAutosaveShown()) {
		drv.autosaveShown++;
	} else if (drv.autosaveShown) {
		p = drvAppendStr(drv.line, "- autosave indicator");
		p = drvAppendField(p, "frames", drv.autosaveShown);
		*p++ = '\n';
		*p = '\0';
		drvLogWrite(drv.line);
		drv.autosaveShown = 0;
	}
	if (writes == drv.autosaveWrites)
		return;
	drv.autosaveWrites = writes;
	p = drvAppendStr(drv.line, "- autosave written");
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
	drvLogState();
}

/* Soak: each pick writes a few script lines for the state the game is in (title, field, battle, event, menu), from
   the item's own generator, so a seed replays the same run. Weights are per button or per action. */
static const char *const drvSoakButtons[] = {"circle", "cross", "up", "down", "left", "right", "triangle", "square",
	"start", "select", "l1", "r1", "l2", "r2"};
static const u8 drvSoakBattleWeights[] = {45, 10, 8, 12, 6, 8, 4, 3, 2, 0, 1, 1, 0, 0};
static const u8 drvSoakEventWeights[] = {55, 10, 10, 10, 4, 4, 3, 2, 2, 0, 0, 0, 0, 0};
static const u8 drvSoakMenuWeights[] = {28, 25, 10, 14, 6, 8, 4, 2, 1, 0, 1, 1, 0, 0};
static const u8 drvSoakFieldWeights[] = {15, 8, 20, 10, 10, 10, 8, 3, 8, 3, 2, 2, 1, 1};

/* Settings a player can change in play; input.confirm and the language stay, since they change what the presses do. */
static const char *const drvSoakSettings[] = {
	"render.internal_scale 1", "render.internal_scale 2", "render.internal_scale 4", "render.internal_scale 8",
	"render.widescreen off", "render.widescreen 16:9", "render.widescreen 21:9",
	"render.frame_interpolation true", "render.frame_interpolation false",
	"render.dithering original", "render.dithering off", "render.geometry_precision original",
	"render.geometry_precision subpixel", "render.texture_filtering nearest", "render.texture_filtering bilinear",
	"display.screen_filter nearest", "display.screen_filter sharp_bilinear", "display.screen_filter crt",
	"display.aspect original", "display.aspect stretch", "display.integer_scale true", "display.integer_scale false",
	"play.battle_speed standard", "play.battle_speed fast", "play.battle_speed max", "play.battle_speed skip",
	"play.text_speed normal", "play.text_speed fast", "play.text_speed instant",
	"play.movement_speed standard", "play.movement_speed fast",
	"play.retry_battle off", "play.retry_battle on", "play.retry_battle auto",
	"play.autosave true", "play.autosave false", "play.default_names true", "play.default_names false",
	"play.fix_breaking_bugs true", "play.fix_breaking_bugs false", "play.fix_behaviour_bugs true",
	"play.fix_behaviour_bugs false", "play.difficulty easy", "play.difficulty normal", "play.difficulty expert",
	"play.encounter_rate 50", "play.encounter_rate 200", "play.damage_taken 50", "play.damage_taken 200",
	"play.exp_gain 200", "play.money_gain 200", "input.rumble off", "input.rumble on",
};

/* Options item words: CONFIG page rows, values and pages. */
static const char *const drvSoakOptionsWords[] = {"up", "down", "down", "left", "right", "right", "l1", "r1", "circle"};

static u32 drvSoakRand(u32 n) {
	u32 x = drv.soakRand;
	x ^= x << 13;
	x ^= x >> 17;
	x ^= x << 5;
	drv.soakRand = x;
	return n != 0 ? x % n : 0;
}

/* An index into weights, picked by weight. */
static s32 drvSoakPick(const u8 *weights, s32 count) {
	u32 total = 0, r;
	s32 i;
	for (i = 0; i < count; i++)
		total += weights[i];
	r = drvSoakRand(total);
	for (i = 0; i < count - 1; i++) {
		if (r < weights[i])
			return i;
		r -= weights[i];
	}
	return count - 1;
}

static char *drvSoakArg(char *p, s32 value) {
	*p++ = ' ';
	return drvAppendInt(p, value);
}

static char *drvSoakLine(char *p, const char *word, s32 value) {
	p = drvAppendStr(p, word);
	*p++ = ' ';
	p = drvAppendInt(p, value);
	*p++ = '\n';
	*p = '\0';
	return p;
}

/* `location` of the running field, so items that reach the location scene stay where the player is. */
static char *drvSoakHere(char *p) {
	p = drvAppendStr(p, "location");
	p = drvSoakArg(p, SCENE_STATE[SCENE_CURRENT]);
	p = drvSoakArg(p, SCENE_LOCATION->map);
	p = drvSoakArg(p, SCENE_LOCATION->x);
	p = drvSoakArg(p, SCENE_LOCATION->y);
	p = drvSoakArg(p, SCENE_LOCATION->dir);
	*p++ = '\n';
	*p = '\0';
	return p;
}

/* COUNT presses picked by weights, each held one frame, with 2-13 frames after it. */
static char *drvSoakPresses(char *p, const u8 *weights, s32 count) {
	s32 i;
	for (i = 0; i < count; i++) {
		p = drvAppendStr(p, "hold ");
		p = drvSoakLine(p, drvSoakButtons[drvSoakPick(weights, sizeof(drvSoakButtons) / sizeof(drvSoakButtons[0]))], 1);
		p = drvSoakLine(p, "wait", 2 + (s32)drvSoakRand(12));
	}
	return p;
}

/* Circle every 8 frames for FRAMES (names entered as press circle does), then no presses. */
static char *drvSoakCircle(char *p, s32 frames) {
	p = drvAppendStr(p, "press circle 8\n");
	p = drvSoakLine(p, "wait", frames);
	return drvAppendStr(p, "press none 0\n");
}

/* An event procedure at its location; a battle talk procedure goes through the talk item instead, which sets up the
   battle and the talk it runs in (started as an event it finds no battle). */
static char *drvSoakEvent(char *p) {
	const drvEventLocation_t *e = &drvEventLocations[drvSoakRand(EVENT_LOCATION_COUNT)];
	if (e->file >= TALK_FILE_FIRST) {
		const drvTalk_t *t = &drvTalks[drvSoakRand(TALK_COUNT)];
		p = drvAppendStr(p, "frames 1200\npress circle 20\ntalk");
		p = drvSoakArg(p, t->file);
		p = drvSoakArg(p, t->proc);
		return drvAppendStr(p, "\npress none 0\n");
	}
	p = drvSoakLine(p, "frames", 300 + (s32)drvSoakRand(1500));
	p = drvAppendStr(p, "press circle 10\nevent");
	p = drvSoakArg(p, e->file);
	p = drvSoakArg(p, e->proc);
	return drvAppendStr(p, "\npress none 0\n");
}

/* At the title: a start point from the scene catalog, the title menu by hand, or the save state. */
static char *drvSoakTitle(char *p) {
	static const u8 weights[] = {25, 15, 20, 8, 12, 12};
	s32 n, i;
	u8 *title = drvGetTitleWork();
	drv.soakFree = drv.frames;
	if (title == NULL || title[TITLE_STATE] != TITLE_MENU) {
		/* Logos, attract text, a return to the title on its way: START as a player presses it. */
		p = drvAppendStr(p, "hold start 1\n");
		return drvSoakLine(p, "wait", 20 + (s32)drvSoakRand(40));
	}
	switch (drvSoakPick(weights, sizeof(weights))) {
	case 0:
		p = drvAppendStr(p, "frames 120\n");
		return drvSoakLine(p, "warp", (s32)drvSoakRand(WARP_COUNT));
	case 1:
		for (i = 0; i < 8; i++) {
			n = (s32)drvSoakRand(PLACE_TABLE_COUNT);
			if (drvPlace2D[n].valid)
				break;
		}
		if (!drvPlace2D[n].valid)
			n = 0;
		p = drvAppendStr(p, "frames 120\n");
		return drvSoakLine(p, "map2d", n);
	case 2:
		return drvSoakEvent(p);
	case 3:
		p = drvAppendStr(p, "frames 120\n");
		return drvSoakLine(p, "boss", (s32)drvSoakRand(BOSS_TABLE_COUNT));
	case 4:
		/* The menu rows by hand: the card loads, new game, expert; circle through what follows. */
		n = (s32)drvSoakRand(4);
		for (i = 0; i < n; i++)
			p = drvAppendStr(p, "hold down 1\nwait 6\n");
		return drvSoakCircle(p, 300 + (s32)drvSoakRand(900));
	default:
		p = drvAppendStr(p, "loadstate\n");
		return drvSoakLine(p, "wait", 60);
	}
}

/* On the running field with nothing open. */
static char *drvSoakField(char *p) {
	static const char *const directions[] = {"up", "down", "left", "right"};
	static const u8 weights[] = {25, 8, 8, 10, 10, 5, 6, 6, 4, 4, 2, 3, 2, 2, 1, 3};
	s32 scene = SCENE_STATE[SCENE_CURRENT], n, i;
	bool field = scene == SCENE_MAP2D || scene == SCENE_DUNGEON;
	if (field && gameCountParty() == 0) {
		/* The party a new game has by now: the hero and up to three demons, then a first fight. */
		p = drvSoakHere(p);
		p = drvAppendStr(p, "frames 600\nbattle");
		n = (s32)drvSoakRand(4);
		for (i = 0; i < n; i++)
			p = drvSoakArg(p, (s32)drvSoakRand(SOAK_DEMON_LAST + 1));
		return drvAppendStr(p, "\n");
	}
	switch (drvSoakPick(weights, sizeof(weights))) {
	case 0:
		p = drvAppendStr(p, "frames 300\nwalk ");
		return drvSoakLine(p, directions[drvSoakRand(4)], 1 + (s32)drvSoakRand(10));
	case 1:
		if (scene != SCENE_DUNGEON)
			return drvSoakPresses(p, drvSoakFieldWeights, 4);
		p = drvAppendStr(p, "frames 600\n");
		return drvSoakLine(p, "patrol", 2 + (s32)drvSoakRand(12));
	case 2:
		return drvSoakLine(p, "encount", drvSoakRand(4) == 0 ? (s32)drvSoakRand(ENCOUNT_RATE_MAX) : ENCOUNT_RATE_MAX);
	case 3: {
		/* The system menu, or what circle and triangle open; the menu picks take it from there. */
		static const char *const opens[] = {"start", "start", "circle", "triangle"};
		p = drvAppendStr(p, "hold ");
		p = drvSoakLine(p, opens[drvSoakRand(4)], 1);
		return drvAppendStr(p, "wait 20\n");
	}
	case 4:
		return drvSoakPresses(p, drvSoakFieldWeights, 1 + (s32)drvSoakRand(6));
	case 5:
		if (!field)
			return drvSoakLine(p, "wait", 30);
		p = drvSoakHere(p);
		return drvAppendStr(p, "frames 900\nsave\n");
	case 6:
		if (!field)
			return drvSoakLine(p, "wait", 30);
		p = drvSoakHere(p);
		p = drvAppendStr(p, "frames 600\noptions");
		n = (s32)drvSoakRand(10);
		for (i = 0; i < n; i++) {
			*p++ = ' ';
			p = drvAppendStr(p, drvSoakOptionsWords[drvSoakRand(sizeof(drvSoakOptionsWords) / sizeof(drvSoakOptionsWords[0]))]);
		}
		return drvAppendStr(p, "\n");
	case 7:
		p = drvAppendStr(p, "setting ");
		p = drvAppendStr(p, drvSoakSettings[drvSoakRand(sizeof(drvSoakSettings) / sizeof(drvSoakSettings[0]))]);
		return drvAppendStr(p, "\n");
	case 8:
		return drvSoakLine(p, "savestate", 0);
	case 9:
		return drvSoakLine(p, "loadstate", 0);
	case 10:
		p = drvAppendStr(p, "return\n");
		return drvSoakLine(p, "wait", 120);
	case 11:
		return drvSoakEvent(p);
	case 12:
		/* The antique dealer's shop; the event picks buy and sell. */
		return drvAppendStr(p, "frames 1200\nevent 12 1\n");
	case 13:
		p = drvAppendStr(p, "frames 120\n");
		return drvSoakLine(p, "warp", (s32)drvSoakRand(WARP_COUNT));
	case 14:
		return drvAppendStr(p, "altenter\nwait 30\n");
	default:
		return drvSoakLine(p, "wait", 30 + (s32)drvSoakRand(270));
	}
}

/* Writes the next items of the soak into soakScript. */
static void drvSoakWrite(void) {
	char *p = drv.soakScript;
	gameFieldMode_t mode;
	if (drvGetBootState() != BOOT_GAME || drvIsReturningToTitle()) {
		drvSoakTitle(p);
		return;
	}
	mode = drvGetFieldMode();
	if (mode == FIELD_MODE_NONE && !drvIsEventRunning())
		drv.soakFree = drv.frames;
	if (drv.frames - drv.soakFree > SOAK_STUCK && mode != FIELD_MODE_BATTLE && !drvIsEventBattleRunning()) {
		/* The field items end a running event as its map change command does. */
		drv.soakFree = drv.frames;
		p = drvAppendStr(p, "frames 120\n");
		drvSoakLine(p, "warp", (s32)drvSoakRand(WARP_COUNT));
	} else if (!drvIsSceneUp((gameSceneKind_t)SCENE_STATE[SCENE_CURRENT]))
		drvSoakLine(p, "wait", 10);
	else if (mode == FIELD_MODE_BATTLE)
		drvSoakPresses(p, drvSoakBattleWeights, 2 + (s32)drvSoakRand(8));
	else if (drvIsEventRunning() && drvSoakRand(4) == 0)
		drvSoakCircle(p, 60 + (s32)drvSoakRand(240));
	else if (drvIsEventRunning())
		drvSoakPresses(p, drvSoakEventWeights, 2 + (s32)drvSoakRand(8));
	else if (mode == FIELD_MODE_NONE && !drvIsCampRunning())
		drvSoakField(p);
	else
		drvSoakPresses(p, drvSoakMenuWeights, 2 + (s32)drvSoakRand(8));
}

/* Reads one line of the replay file into replayLine, newline included. */
static bool drvReplayLine(void) {
	s32 n = 0;
	if (drv.replayLineHeld)
		return true;
	for (;;) {
		char c;
		if (pcRead(drv.replayFd, &c, 1) <= 0)
			break;
		drv.replayLine[n++] = c;
		if (c == '\n' || n >= LINE_MAX - 1)
			break;
	}
	if (n == 0)
		return false;
	drv.replayLine[n] = '\0';
	drv.replayLineHeld = true;
	return true;
}

/* Copies the next replay lines into soakScript, whole lines only, as many as fit. */
static bool drvReplayRead(void) {
	s32 len = 0;
	while (drvReplayLine()) {
		s32 n = 0;
		while (drv.replayLine[n] != '\0')
			n++;
		if (len + n > SOAK_SCRIPT_MAX - 1)
			break;
		for (s32 i = 0; i < n; i++)
			drv.soakScript[len++] = drv.replayLine[i];
		drv.replayLineHeld = false;
	}
	drv.soakScript[len] = '\0';
	return len > 0;
}

/* Items that change the field, the party or the scene, which must not start or end beside a running battle. Input,
   settings and save state items may: a battle they meet gets their buttons, as a player's. */
static bool drvNeedsField(drvItemKind_t kind) {
	switch (kind) {
	case ITEM_WALK:
	case ITEM_GIVE:
	case ITEM_BIT:
	case ITEM_ALIGN:
	case ITEM_RETURN:
	case ITEM_PARTY:
	case ITEM_JOIN:
	case ITEM_EQUIP:
	case ITEM_STOCK:
	case ITEM_BAG:
	case ITEM_MONEY:
	case ITEM_LEVEL:
	case ITEM_LOCATION:
		return true;
	default:
		return kind >= ITEM_TITLE;
	}
}

static bool drvIsBattleRunning(void) {
	return drvGetBootState() == BOOT_GAME && drvGetFieldMode() == FIELD_MODE_BATTLE;
}

static void drvLogFightOut(const char *status) {
	char *p = drvAppendStr(drv.line, "- fight ");
	p = drvAppendStr(p, status);
	p = drvAppendField(p, "frames", (s32)(drv.frames - drv.fightOutStart));
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Fights a running battle (one a walk or input items met) to its end after and before an item that needs the field;
   true while it runs. A battle that does not end ends the run. */
static bool drvRunFightOut(drvItemKind_t kind) {
	if (!drv.fightOut) {
		if (!drvNeedsField(kind) || !drvIsBattleRunning())
			return false;
		drv.fightOut = true;
		drv.fightOutStart = drv.frames;
		drvLogFightOut("start");
		return true;
	}
	if (!drvIsBattleRunning()) {
		drv.fightOut = false;
		drvLogFightOut("ended");
		return false;
	}
	if (drv.frames - drv.fightOutStart >= BATTLE_END_WAIT_MAX) {
		drvLogFightOut("stuck");
		drvFinish();
	}
	return true;
}

static void drvStep(void) {
	s32 i;
	drvItem_t next;
	drvItemKind_t kind;
	while (!drv.finished) {
		drvItem_t *item = &drv.item;
		if (item->kind != ITEM_NONE) {
			if (!drvIsItemDone())
				return;
			kind = item->kind;
			item->kind = ITEM_NONE;
			if (drvRunFightOut(kind))
				return;
		}
		if (drv.fightOut && drvRunFightOut(ITEM_NONE))
			return;
		if (*drv.next == '\0' && drv.soak) {
			if (drv.replay) {
				if (!drvReplayRead()) {
					drv.soak = false;
					drv.replay = false;
					pcClose(drv.replayFd);
					drv.replayFd = -1;
					drv.next = drv.soakResume;
					continue;
				}
			} else {
				if (drv.frames >= drv.soakEnd) {
					drv.soak = false;
					drv.next = drv.soakResume;
					continue;
				}
				drvSoakWrite();
			}
			drv.next = drv.soakScript;
		}
		if (*drv.next == '\0') {
			drvFinish();
			return;
		}
		drvParseLine(drv.next, &next);
		if (drvRunFightOut(next.kind))
			return;
		drv.next = drvParseLine(drv.next, item);
		drv.itemStart = drv.frames;
		switch (item->kind) {
		case ITEM_WAIT:
		case ITEM_HOLD:
			break;
		case ITEM_KEYS:
			drv.optionsNext = item->text;
			drv.optionsLast = drv.frames;
			drv.keysLeft = 0;
			break;
		case ITEM_QUEUE:
			drvAppendQueue(item->text);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_FUSION:
			drv.fusion = (drvFusion_t){.row = item->args[0], .logged = -1};
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_RAG:
			drv.rag = (drvRag_t){.on = true, .pendingKey = -1, .logged = -1};
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_SHOP:
			drv.shop = (drvShop_t){.on = true, .sellCount = item->argCount / 2, .logged = -1};
			for (i = 0; i < drv.shop.sellCount; i++) {
				drv.shop.sells[i][0] = item->args[2 * i];
				drv.shop.sells[i][1] = item->args[2 * i + 1];
			}
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_ANSWERS:
			for (i = 0; item->text[i] != '\0'; i++)
				drv.answers[i] = item->text[i];
			drv.answers[i] = '\0';
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_SAVE_ANSWERS:
			for (i = 0; item->text[i] != '\0'; i++)
				drv.saveAnswers[i] = item->text[i];
			drv.saveAnswers[i] = '\0';
			drv.saveAnswered = 0;
			drv.saveKey = SAVE_KEY_NONE;
			drv.saveMissed = false;
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_PARTY:
			if (drvGetBootState() == BOOT_GAME && gameCountParty() == 0) {
				drvFillParty(item, 0);
				drvLogItem(item, "ok");
			} else
				drvLogItem(item, "bad");
			item->kind = ITEM_NONE;
			break;
		case ITEM_JOIN: {
			s32 cmd[EVENT_ARG0 / 4 + 1];
			bool ok = drvGetBootState() == BOOT_GAME;
			if (ok) {
				cmd[EVENT_ARG0 / 4] = item->args[0];
				gameJoinParty(cmd);
				drvSetStartEquip(item->args[0]);
			}
			drvLogItem(item, ok ? "ok" : "bad");
			item->kind = ITEM_NONE;
			break;
		}
		case ITEM_EQUIP:
			gameSetEquip(item->args[0], item->args[1], item->args[2]);
			gameSetCharParams(item->args[0]);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_STOCK:
			if (drvGetBootState() == BOOT_GAME)
				drvFillStock(item->args[0], item->args[1]);
			drvLogItem(item, drvGetBootState() == BOOT_GAME ? "ok" : "bad");
			item->kind = ITEM_NONE;
			break;
		case ITEM_BAG:
			for (i = 0; i < ITEM_ID_COUNT; i++)
				gameAddItem(i, item->args[0]);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_MONEY:
			PARTY_MACCA = item->args[0];
			PARTY_MAG = item->args[1];
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_LEVEL:
			drvSpreadHeroPoints(item->args[0]);
			drvSetHeroLevel(item->args[0]);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_WALK:
			drv.walking = false;
			drv.walkMoves = 0;
			drv.walkTurn = false;
			break;
		case ITEM_WAITOVL:
			drv.ovlLoaded = 0;
			break;
		case ITEM_FRAMES:
			drv.budget = (u32)item->args[0];
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_SAVESTATE:
		case ITEM_LOADSTATE:
			drv.stateRequest = item->kind == ITEM_SAVESTATE ? STATE_REQUEST_SAVE : STATE_REQUEST_LOAD;
			drv.stateAt = drv.frames + (u32)item->args[0];
			drv.stateWhen = (drvStateWhen_t)item->args[1];
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			drvPostState();
			break;
		case ITEM_CLOSE:
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			drvRequestClose();
			break;
		case ITEM_ALTENTER:
			drvToggleScreenMode();
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_SETTING:
			drvLogItem(item, drvSetSetting(item->text) ? "ok" : "bad");
			item->kind = ITEM_NONE;
			break;
		case ITEM_LOSEDEVICE:
			drvLoseDevice();
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_SOAK:
			drv.soak = true;
			drv.soakRand = (u32)item->args[0] * 2654435761u + 1;
			drv.soakEnd = drv.frames + (u32)item->args[1];
			drv.soakFree = drv.frames;
			drv.soakResume = drv.next;
			drv.soakScript[0] = '\0';
			drv.next = drv.soakScript;
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_REPLAY:
			drv.replayFd = pcOpen(item->text, 0);
			drv.replay = drv.replayFd >= 0;
			drv.soak = drv.replay;
			drv.replayLineHeld = false;
			drv.soakResume = drv.next;
			drv.soakScript[0] = '\0';
			drvLogItem(item, drv.replay ? "ok" : "bad");
			item->kind = ITEM_NONE;
			if (drv.replay)
				drv.next = drv.soakScript;
			break;
		case ITEM_RETURN:
			break;
		case ITEM_PRESS:
			drv.pressButtons = (u32)item->args[0];
			drv.pressEvery = (u32)item->args[1];
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_TAG:
			drvSendTag(&drv.tag, item->text);
			drvLogItem(item, drv.tag.status == 0 ? "ok" : "noport");
			item->kind = ITEM_NONE;
			break;
		case ITEM_PACE:
			drv.paced = item->args[0] != 0;
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_EXIT:
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			drvFinish();
			return;
		case ITEM_MOVIE:
			drv.movieSkip = item->args[0] != 0;
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_RETRY:
			drv.retryLimit = item->args[0];
			drv.retryCount = 0;
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_GIVE:
			gameAddItem(item->args[0], item->args[1]);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_BIT:
			gameSetEventBit((u32)item->args[0]);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_ALIGN:
			gameSetAlign(JOIN_HERO, item->args[0]);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_ENEMYACT:
			drv.enemyAct = item->args[0];
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_ENCOUNT:
			gameClearEventBit(EVENT_BIT_NO_ENCOUNT);
			gameSetEncountRate(item->args[0]);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_LOCATION:
			drvSetLocation(item);
			drvLogItem(item, "ok");
			item->kind = ITEM_NONE;
			break;
		case ITEM_NONE:
			break;
		default:
			drv.entered = 0;
			drv.caller = item->kind == ITEM_EVENT ? drvFindEventCaller(item->args[0], item->args[1]) : NULL;
			drv.reached = -1;
			drv.procEntered = false;
			drv.talk = item->kind == ITEM_TALK ? &drvTalkSetups[drvFindTalk(item->args[0], item->args[1])->setup] : NULL;
			drv.talkWork = NULL;
			drv.skipped = false;
			drv.lastState = -1;
			drv.enemy = -1;
			drv.fight = false;
			drv.fightResult = NULL;
			drv.windows = 0;
			drv.windowOpen = false;
			drv.answered = 0;
			drv.answeredLogged = 0;
			drv.answerOpen = false;
			drv.branch = item->kind == ITEM_EVENT && drv.caller == NULL ? drvFindBranch(item->args[0], item->args[1], drv.answers) : NULL;
			drv.windowSeenCount = 0;
			drv.rolls = 0;
			drv.fights = 0;
			drv.inFight = false;
			drv.pathSetUp = false;
			drv.sceneRequested = false;
			drv.talkBlocksScene = false;
			drv.overlayRequested = false;
			drv.saveTask = NULL;
			drv.optionsNext = item->text;
			drv.optionsLast = 0;
			if (item->kind == ITEM_FIELD)
				drvSetLocation(item);
			else if (item->kind == ITEM_MAP2D || item->kind == ITEM_MAP3D || item->kind == ITEM_WARP || item->kind == ITEM_ROOMS ||
			         item->kind == ITEM_BOSS ||
			         item->kind == ITEM_EVENT || item->kind == ITEM_TALK)
				drvSetFieldItemLocation(item);
			drv.phase = PHASE_NONE;
			drvLogItem(item, "start");
			drvSetPhase(PHASE_ENTER);
			return;
		}
	}
}

/* The open event window (yes/no, choice) and the option the path answers; -1 when none is open. */
static s32 drvGetWindowAnswer(const drvPath_t *path, s32 *cursor) {
	u8 *ev = EVENT_WORK;
	u32 op;
	gameTask_t *win;
	char a;
	bool open = false;
	if (ev != NULL && drvIsEventRunning()) {
		op = *(u16 *)(ev + EVENT_CMD) + 0x40;
		win = *(gameTask_t **)(ev + EVENT_CMD_TASK);
		open = (op == EVENT_OP_YESNO || op == EVENT_OP_CHOICE) && *(u32 *)(ev + EVENT_CMD_STEP) == 1 && win != NULL &&
		       win->work != NULL;
	}
	if (open && !drv.windowOpen) drv.windows++;
	drv.windowOpen = open;
	if (!open) return -1;
	*cursor = ((s16 *)win->work)[WINDOW_CURSOR];
	a = drv.windows <= (s32)drvStrLen(path->answers) ? path->answers[drv.windows - 1] : 'y';
	return a == 'n' ? 1 : (a >= '0' && a <= '9') ? a - '0' : 0;
}

/* The battle menu buttons that pick START on the start menu, HERO on the hero's menu, MEMBER on each other member's
   menu and circle for the rest (messages, the confirm window). A round in which every member defends ends with both
   sides standing, and an event battle then hands the round back to the event (BattleAttack sets BtUpdateReturn:
   ovlBtGetReturn 4). */
static u32 drvGetBattleMenuButtons(s16 start, s16 hero, s16 member) {
	gameTask_t *main = BATTLE_MAIN_TASK, *menu;
	s16 state, cursor, target;
	if (!drvIsGameAddress(main) || main->work == NULL)
		return PAD_CIRCLE;
	state = *(s16 *)(main->work + BTL_STATE);
	if (state == BTL_STATE_COMMAND) {
		menu = *(gameTask_t **)(main->work + BTL_START_MENU);
		target = start;
	} else if (state == BTL_STATE_MEMBER && *(s16 *)(main->work + BTL_STEP) == BTL_STEP_MENU) {
		menu = *(gameTask_t **)(main->work + BTL_MEMBER_MENU);
		target = *(u16 *)(main->work + BTL_CHR_POS) == 0 ? hero : member;
	} else {
		return PAD_CIRCLE;
	}
	if (!drvIsGameAddress(menu) || menu->work == NULL)
		return 0;
	cursor = *(s16 *)(menu->work + CMD_MENU_CURSOR);
	if (cursor == target) return PAD_CIRCLE;
	return cursor < target ? PAD_RIGHT : PAD_LEFT;
}

/* The first living enemy of group GROUP, -1 when none lives. */
static s32 drvGetGroupTarget(s32 group) {
	for (s32 i = 0; i < BTL_GROUP_SIZE; i++) {
		s32 chr = ENEMY_RECORD_FIRST + group * BTL_GROUP_SIZE + i;
		if (gameIsAlive(chr)) return chr;
	}
	return -1;
}

/* The attack attribute of a command the member has not taken yet, as D1BSubActAtrGet would give it. */
static s32 drvGetCmdAtr(s32 chr, s32 cmd, s32 skill) {
	u32 par[4] = {0};
	if (cmd == BTL_CMD_MAGIC || cmd == BTL_CMD_EXTRA) return gameGetSkillAtr(skill);
	if (cmd != BTL_CMD_SWORD && cmd != BTL_CMD_GUN) return 0;
	gameGetItemParam(gameGetEquip(chr, cmd == BTL_CMD_SWORD ? EQUIP_SWORD : EQUIP_BULLETS), ITEM_PAR_ATR, (u8 *)par);
	return (s32)par[0];
}

/* How hard the command would hit TARGET, to rank the choices: the first terms of the game's damage code
   (D1BSubDamegeMake, D1BSubMgcDmgMake) from its getters, then the target's rate for the attribute, applied by the
   game. An absorbed attack ranks below zero. */
static s32 drvRankAttack(s32 chr, s32 cmd, s32 skill, s32 target) {
	s32 rate = gameGetAtrAdjRate(target, drvGetCmdAtr(chr, cmd, skill));
	s32 def = gameGetDefense(target) & 0xFFFF, value, attack;
	if ((cmd == BTL_CMD_MAGIC || cmd == BTL_CMD_EXTRA) && skill < SKILL_PHYSICAL) {
		value = 8 * gameGetSkillPower(skill) * (gameGetMagicAttack(chr) & 0xFFFF) /
		        (def / 8 + (gameGetMagicAttack(target) & 0xFFFF) + 1);
	} else {
		attack = gameGetAttack(chr, chr < CHR_DEMON_FIRST && cmd == BTL_CMD_GUN ? ATTACK_GUN : ATTACK_SWORD) & 0xFFFF;
		value = 8 * attack * (attack / 4 + 4) / (def + 1);
	}
	value = gameApplyAtrRate(value, rate);
	return rate == ATR_RATE_ABSORB ? -value : value;
}

/* True when the member's MAGIC (or EXTRA) list would show SKILL and the skill can hurt an enemy now. */
static bool drvIsAttackSkill(s32 chr, s32 cmd, s32 skill) {
	s32 count;
	if (skill == SKILL_NONE || !(SKILL_TABLE[skill * SKILL_TABLE_SIZE] & SKILL_IN_BATTLE)) return false;
	if (cmd == BTL_CMD_MAGIC ? skill >= SKILL_EXTRA_FIRST : skill < SKILL_EXTRA_FIRST || skill >= SKILL_EXTRA_END)
		return false;
	count = gameGetSkillCount(skill);
	return gameGetSkillPower(skill) > 0 && count != SKILL_COUNT_ALLY && count != SKILL_COUNT_ALLIES &&
	       (s16)gameGetSkillCost(skill) <= (s16)gameGetMp(chr);
}

/* The stock demon COMP SUMMON would list with the highest level, or -1. */
static s32 drvFindSummon(void) {
	s32 best = -1;
	for (s32 chr = CHR_DEMON_FIRST; chr < CHR_STOCK_END; chr++) {
		if (!gameExists(chr) || gameIsDead(chr) || gameIsInParty(chr) || !gameCheckAlign(JOIN_HERO, chr) ||
		    PARTY_MACCA < gameGetLevel(chr) * SUMMON_MACCA_PER_LEVEL)
			continue;
		if (best < 0 || gameGetLevel(chr) > gameGetLevel(best)) best = chr;
	}
	return best;
}

/* The empty party slot COMP SUMMON fills, or -1. */
static s32 drvFindEmptySlot(void) {
	for (s32 slot = 0; slot < PARTY_SLOTS; slot++)
		if (drvGetPartySlot(slot) < 0) return slot;
	return -1;
}

/* True when member CHR's menu has command CMD and the member can take it now. */
static bool drvHasCmd(s32 chr, s32 cmd) {
	s32 message;
	for (s32 row = 0; row < BTL_MENU_ROWS; row++)
		if (gameGetMenuCmd((s16)chr, (s16)row) == cmd) return gameCheckCmd(chr, cmd, &message) != 0;
	return false;
}

/* The count of ITEM left in the battle's item list. */
static s32 drvGetBattleItemCount(s32 item) {
	gameTask_t *main = BATTLE_MAIN_TASK;
	const u8 *items;
	if (!drvIsGameAddress(main) || main->work == NULL) return 0;
	items = main->work + BTL_ITEMS;
	for (s32 i = 0; i < BTL_ITEM_COUNT && items[2 * i] != BTL_ITEMS_END; i++)
		if (items[2 * i] == item) return items[2 * i + 1];
	return 0;
}

/* The item left in the battle's list that cures the status keeping CHR from acting, or -1. */
static s32 drvFindCureItem(s32 chr) {
	u16 status = gameGetStatus(chr);
	if (status & STATUS_DEAD) return -1;
	for (s32 i = 0; i < CURE_COUNT; i++)
		if ((status & drvCures[i].status) && drvGetBattleItemCount(drvCures[i].item) > 0) return drvCures[i].item;
	return -1;
}

/* The party slot of a member an item can cure that no member chose to cure this round, its item in ITEM; or -1. */
static s32 drvFindCureSlot(s32 *item) {
	s32 slot, chr;
	if (drv.cureRound != drv.battleRound) {
		drv.cureRound = drv.battleRound;
		drv.cureMask = 0;
	}
	for (slot = 0; slot < PARTY_SLOTS; slot++) {
		chr = drvGetPartySlot(slot);
		if (chr < 0 || (drv.cureMask & (1u << chr))) continue;
		if ((*item = drvFindCureItem(chr)) >= 0) return slot;
	}
	return -1;
}

/* True when fewer of the party's demons can fight than the boss party brought (alive, and acting or curable by an
   item; a status no item cures counts as gone), the hero can use COMP, the party has room for another demon, a stock
   demon can take the place and the hero has not tried a summon this round. */
static bool drvWantSummon(void) {
	s32 living = 0, demons = 0, slot, chr;
	for (slot = 0; slot < PARTY_SLOTS; slot++) {
		chr = drvGetPartySlot(slot);
		if (chr < CHR_DEMON_FIRST) continue;
		demons++;
		if (gameIsAlive(chr) && (!(gameGetStatus(chr) & STATUS_DISABLED) || drvFindCureItem(chr) >= 0)) living++;
	}
	return drv.summonRound != drv.battleRound && living < BOSS_PARTY_DEMONS && drvHasCmd(JOIN_HERO, BTL_CMD_COMP) &&
	       demons < gameGetPartyDemonMax() && drvFindEmptySlot() >= 0 && drvFindSummon() >= 0;
}

/* A player's choice for member CHR: a member with ITEM cures a member whose status an item cures; the hero summons
   when a party demon is gone; else of the attacks the member's menu has and can take now (SWORD, GUN, ATTACK, each
   MAGIC and EXTRA skill) the one with the highest rank against the first living enemy of each group. DEFEND when none
   can hurt. */
static void drvChooseBattleCmd(s32 chr, drvBattleChoice_t *choice) {
	s32 best = 0, row, cmd, group, target, i, count, skill, message, rank, item, slot;
	u8 *record = PARTY_RECORDS + chr * PARTY_RECORD_SIZE;
	choice->cmd = BTL_CMD_DEFEND;
	choice->skill = -1;
	choice->group = 0;
	choice->slot = -1;
	choice->kind = -1;
	/* Battleitem: until the item's count drops, the hero's item on the prepared member's slot (an enemy group's item on
	   group 0); the others defend, so the enemies still stand when the item's turn comes. A surprise round or PANIC
	   (_BtBadActChk, 1 in 4) can cost the hero his turn as it does a player, who chooses the item again. */
	if (drv.item.kind == ITEM_BATTLE_ITEM && !drv.useDone && drvGetBattleItemCount(drv.item.args[0]) > 0) {
		u8 par[4] = {0, 0, 0, 0};
		if (chr != JOIN_HERO) return;
		gameGetItemParam(drv.item.args[0], ITEM_PAR_TARGET, par);
		choice->cmd = BTL_CMD_ITEM;
		choice->skill = (s16)drv.item.args[0];
		choice->kind = par[0];
		for (slot = 0; slot < PARTY_SLOTS && drv.useTarget >= 0; slot++)
			if (drvGetPartySlot(slot) == drv.useTarget) choice->slot = (s16)slot;
		return;
	}
	if (drvHasCmd(chr, BTL_CMD_ITEM) && (slot = drvFindCureSlot(&item)) >= 0) {
		choice->cmd = BTL_CMD_ITEM;
		choice->skill = (s16)item;
		choice->slot = (s16)slot;
		drv.cureMask |= 1u << drvGetPartySlot(slot);
		return;
	}
	if (chr == JOIN_HERO && drvWantSummon()) {
		choice->cmd = BTL_CMD_COMP;
		drv.summonRound = drv.battleRound;
		return;
	}
	for (row = 0; row < BTL_MENU_ROWS; row++) {
		cmd = gameGetMenuCmd((s16)chr, (s16)row);
		if (cmd != BTL_CMD_SWORD && cmd != BTL_CMD_GUN && cmd != BTL_CMD_ATTACK && cmd != BTL_CMD_MAGIC &&
		    cmd != BTL_CMD_EXTRA)
			continue;
		if (!gameCheckCmd(chr, cmd, &message)) continue;
		count = 1;
		if (cmd == BTL_CMD_MAGIC || cmd == BTL_CMD_EXTRA)
			count = chr < CHR_DEMON_FIRST ? (gameSetSkillList(chr), gameCountSkills(chr)) : CHR_DEMON_SKILLS;
		for (i = 0; i < count; i++) {
			skill = cmd == BTL_CMD_MAGIC || cmd == BTL_CMD_EXTRA ? record[CHR_SKILLS + i] : -1;
			if (skill >= 0 && !drvIsAttackSkill(chr, cmd, skill)) continue;
			for (group = 0; group < BTL_GROUPS; group++) {
				if ((target = drvGetGroupTarget(group)) < 0) continue;
				rank = drvRankAttack(chr, cmd, skill, target);
				if (rank <= best) continue;
				best = rank;
				choice->cmd = (s16)cmd;
				choice->skill = (s16)skill;
				choice->group = (s16)group;
			}
		}
	}
}

/* Logs `- battle choice round=R chr=C cmd=K skill=S group=G [slot=N]` for each choice (ITEM: skill the item, slot
   the member's party slot). */
static void drvLogBattleChoice(const drvBattleChoice_t *choice) {
	char *p = drvAppendStr(drv.line, "- battle choice");
	p = drvAppendField(p, "round", drv.battleRound);
	p = drvAppendField(p, "chr", choice->chr);
	p = drvAppendField(p, "cmd", choice->cmd);
	p = drvAppendField(p, "skill", choice->skill);
	p = drvAppendField(p, "group", choice->group);
	if (choice->slot >= 0) p = drvAppendField(p, "slot", choice->slot);
	if (choice->kind >= 0) p = drvAppendField(p, "kind", choice->kind);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* The button that moves a cursor from CURSOR to TARGET (BACK and ON its directions), circle once there. */
static u32 drvMoveCursor(s32 cursor, s32 target, u32 back, u32 on) {
	if (cursor == target) return PAD_CIRCLE;
	return cursor < target ? on : back;
}

/* The button that moves the party slot grid cursor (work W) to SLOT, circle once there. */
static u32 drvMoveGridCursor(const u8 *w, s32 slot) {
	if (*(const s16 *)(w + GRID_CURSOR_ROW) != slot / GRID_COLUMNS)
		return drvMoveCursor(*(const s16 *)(w + GRID_CURSOR_ROW), slot / GRID_COLUMNS, PAD_UP, PAD_DOWN);
	return drvMoveCursor(*(const s16 *)(w + GRID_CURSOR_COLUMN), slot % GRID_COLUMNS, PAD_LEFT, PAD_RIGHT);
}

/* The list row whose id (skill, item or stock demon) is ID, else the cursor's own row. */
static s32 drvFindListRow(const u8 *main, const u8 *list, s32 id) {
	for (s32 row = 0; row < *(const s16 *)(list + WIN_MENU_ROWS); row++)
		if (main[BTL_LIST_IDS + row] == id) return row;
	return *(const s16 *)(list + WIN_MENU_CURSOR);
}

/* Boss with a party: the buttons a player presses in battle. FIGHT each round; on each member's menu the row of the
   member's choice (drvChooseBattleCmd), in the MAGIC or EXTRA list its skill, on the group cursor its group; the
   hero's COMP takes SUMMON, the stock demon of the highest level and an empty slot; ITEM takes the cure item and the
   cured member's slot. Circle for the rest. */
static u32 drvGetPlayerBattleButtons(void) {
	gameTask_t *main = BATTLE_MAIN_TASK, *task;
	drvBattleChoice_t *choice = &drv.choice;
	u8 *work, *w;
	s16 state, step, chr, cmdStep, pairStep;
	s32 row, slot;
	if (!drvIsGameAddress(main) || main->work == NULL) return PAD_CIRCLE;
	work = main->work;
	state = *(s16 *)(work + BTL_STATE);
	if (state == BTL_STATE_COMMAND) {
		if (!drv.startMenuOpen) drv.battleRound++;
		drv.startMenuOpen = true;
		choice->menu = NULL;
		return drvGetBattleMenuButtons(CMD_FIGHT, CMD_DEFEND, CMD_DEFEND);
	}
	drv.startMenuOpen = false;
	step = *(s16 *)(work + BTL_STEP);
	chr = *(s16 *)(work + BTL_CHR_POS);
	if (state != BTL_STATE_MEMBER || step != BTL_STEP_MENU) choice->menu = NULL;
	if (state != BTL_STATE_MEMBER) return PAD_CIRCLE;
	if (step == BTL_STEP_MENU) {
		task = *(gameTask_t **)(work + BTL_MEMBER_MENU);
		if (!drvIsGameAddress(task) || task->work == NULL) return 0;
		if (choice->menu != task) {
			choice->menu = task;
			choice->chr = chr;
			drvChooseBattleCmd(chr, choice);
			drvLogBattleChoice(choice);
		}
		for (row = 0; row < *(s16 *)(task->work + CMD_MENU_COUNT); row++)
			if (gameGetMenuCmd(chr, (s16)row) == choice->cmd) break;
		return drvMoveCursor(*(s16 *)(task->work + CMD_MENU_CURSOR), row, PAD_LEFT, PAD_RIGHT);
	}
	if (step != BTL_STEP_CMD) return PAD_CIRCLE;
	cmdStep = *(s16 *)(work + BTL_CMD_STEP);
	pairStep = *(s16 *)(work + BTL_PAIR_STEP);
	if (choice->cmd == BTL_CMD_COMP) {
		task = *(gameTask_t **)(work + (cmdStep == BTL_CMD_STEP_SUMMON && pairStep == BTL_SUMMON_STEP_LIST
		                                    ? BTL_MEMBER_MENU : BTL_COMP_MENU));
		if (!drvIsGameAddress(task) || (w = task->work) == NULL) return 0;
		if (cmdStep == BTL_CMD_STEP_COMP)
			return drvMoveCursor(*(s16 *)(w + CMD_MENU_CURSOR), COMP_MENU_SUMMON_ROW, PAD_LEFT, PAD_RIGHT);
		if (cmdStep != BTL_CMD_STEP_SUMMON) return 0;
		if (pairStep == BTL_SUMMON_STEP_LIST)
			return drvMoveCursor(*(s16 *)(w + WIN_MENU_CURSOR), drvFindListRow(work, w, drvFindSummon()), PAD_UP,
			                     PAD_DOWN);
		if (pairStep != BTL_SUMMON_STEP_SLOT || (slot = drvFindEmptySlot()) < 0) return 0;
		return drvMoveGridCursor(w, slot);
	}
	if (choice->cmd == BTL_CMD_ITEM) {
		if (cmdStep == BTL_CMD_STEP_ITEM_LIST) {
			task = *(gameTask_t **)(work + BTL_MEMBER_MENU);
			if (!drvIsGameAddress(task) || (w = task->work) == NULL) return 0;
			return drvMoveCursor(*(s16 *)(w + WIN_MENU_CURSOR), drvFindListRow(work, w, choice->skill), PAD_UP,
			                     PAD_DOWN);
		}
		if (cmdStep == BTL_CMD_STEP_ITEM_GRID) {
			if (choice->slot < 0) return 0;
			task = *(gameTask_t **)(work + BTL_GRID_CURSOR);
			if (!drvIsGameAddress(task) || (w = task->work) == NULL) return 0;
			return drvMoveGridCursor(w, choice->slot);
		}
		/* An enemy group's item: the group cursor below. */
		if (choice->kind != ITEM_TARGET_GROUP) return 0;
	}
	if (pairStep == BTL_PAIR_STEP_CURSOR) {
		task = *(gameTask_t **)(work + BTL_GROUP_CURSOR);
		if (!drvIsGameAddress(task) || task->work == NULL) return 0;
		return drvMoveCursor(*(s16 *)(task->work + GROUP_CURSOR_GROUP), choice->group, PAD_LEFT, PAD_RIGHT);
	}
	if ((choice->cmd == BTL_CMD_MAGIC || choice->cmd == BTL_CMD_EXTRA) && cmdStep == BTL_CMD_STEP_LIST) {
		task = *(gameTask_t **)(work + BTL_MEMBER_MENU);
		if (!drvIsGameAddress(task) || (w = task->work) == NULL) return 0;
		return drvMoveCursor(*(s16 *)(w + WIN_MENU_CURSOR), drvFindListRow(work, w, choice->skill), PAD_UP, PAD_DOWN);
	}
	return 0;
}

/* Command: logs `- battle cmd row=R cursor=C count=N frame=F` once per battle, when the hero's menu first opens. */
static void drvLogCmdRow(void) {
	gameTask_t *main = BATTLE_MAIN_TASK, *menu;
	char *p = drv.line;
	if (drv.cmdRowLogged || !drvIsGameAddress(main) || main->work == NULL ||
	    *(s16 *)(main->work + BTL_STATE) != BTL_STATE_MEMBER || *(s16 *)(main->work + BTL_STEP) != BTL_STEP_MENU ||
	    *(u16 *)(main->work + BTL_CHR_POS) != 0)
		return;
	menu = *(gameTask_t **)(main->work + BTL_MEMBER_MENU);
	if (!drvIsGameAddress(menu) || menu->work == NULL)
		return;
	p = drvAppendStr(p, "- battle cmd");
	p = drvAppendField(p, "row", drv.item.args[0]);
	p = drvAppendField(p, "cursor", *(s16 *)(menu->work + CMD_MENU_CURSOR));
	p = drvAppendField(p, "count", *(s16 *)(menu->work + CMD_MENU_COUNT));
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
	drv.cmdRowLogged = true;
}

/* The work of the running task whose procedure is FUNC, or NULL. */
static u8 *drvGetTaskWork(u32 func) {
	for (gameTask_t *task = TASK_LIST; task->next != TASK_LIST_END; task = (gameTask_t *)task->next)
		if (task->func == func)
			return task->work;
	return NULL;
}

/* Retry: the answer to the port's Retry / Give up window, Retry for the first retryLimit windows. */
static u32 drvGetRetryButtons(const u8 *prompt) {
	s32 answer = drv.retryCount < drv.retryLimit ? RETRY_CHOICE_RETRY : RETRY_CHOICE_GIVE_UP;
	s32 cursor = *(const s16 *)(prompt + WIN_MENU_CURSOR);
	if (drv.frames % BATTLE_PRESS_EVERY != 0) return 0;
	if (cursor != answer) return answer > cursor ? PAD_DOWN : PAD_UP;
	return PAD_CIRCLE;
}

/* The system menu's window work while field mode 4 runs, else NULL. */
static const u8 *drvGetSysMenuWindow(void) {
	u8 *scene = drvGetSceneWork();
	gameTask_t *mode, *window;
	if (scene == NULL || drvGetFieldMode() != FIELD_MODE_SYSMENU)
		return NULL;
	mode = *(gameTask_t **)(scene + SCENE_WORK_MODE_TASK);
	if (!drvIsGameAddress(mode) || mode->work == NULL)
		return NULL;
	window = *(gameTask_t **)(mode->work + SYSMENU_WORK_WINDOW);
	return drvIsGameAddress(window) ? window->work : NULL;
}

/* Load in game: START opens the system menu, DOWN moves to the LOAD row, circle chooses it; on the LOAD screen
   (bootSysMenuRestart) DOWN to the item's row of the load list, then circle until the field is back. */
static u32 drvGetSysMenuLoadButtons(void) {
	u8 *scene = drvGetSceneWork();
	gameTask_t *mode;
	const u8 *window, *card;
	if (drv.frames % BATTLE_PRESS_EVERY != 0)
		return 0;
	if (drvGetFieldMode() == FIELD_MODE_NONE)
		return drv.loadScreen || drvIsEventRunning() || !drvIsFieldIdle() ? 0 : PAD_START;
	mode = scene != NULL && drvGetFieldMode() == FIELD_MODE_SYSMENU ? *(gameTask_t **)(scene + SCENE_WORK_MODE_TASK)
	                                                                : NULL;
	if (!drvIsGameAddress(mode) || mode->work == NULL)
		return 0;
	if (mode->func == ADDR_bootSysMenuRestart) {
		drv.loadScreen = true;
		card = drvGetCardList(*(gameTask_t **)(mode->work + SYSMENU_WORK_WINDOW));
		if (drv.item.args[0] > 0 && card != NULL && *(s16 *)(card + SAVE_CARD_CURSOR) != drv.item.args[0] - 1)
			return PAD_DOWN;
		return PAD_CIRCLE;
	}
	window = drvGetSysMenuWindow();
	if (mode->func != ADDR_bootUpdateSysMenu || window == NULL || *(s16 *)(window + WIN_MENU_ROWS) <= SYSMENU_ROW_LOAD)
		return 0;
	return *(s16 *)(window + WIN_MENU_CURSOR) != SYSMENU_ROW_LOAD ? PAD_DOWN : PAD_CIRCLE;
}

/* Options: START opens the system menu, DOWN moves to the CONFIG row, circle chooses it; then one word of the item
   text per press. */
static u32 drvGetOptionsButtons(void) {
	const u8 *window;
	const char *next;
	s32 buttons;
	if (drv.frames % BATTLE_PRESS_EVERY != 0)
		return 0;
	if (drvGetTaskWork(ADDR_cfgProc) != NULL) {
		if (*drv.optionsNext == '\0')
			return 0;
		next = drvParseButtons(drv.optionsNext, drvButtons, sizeof(drvButtons) / sizeof(drvButtons[0]), &buttons);
		if (next == NULL)
			next = drv.optionsNext + drvStrLen(drv.optionsNext);
		while (drvIsSpace(*next))
			next++;
		drv.optionsNext = next;
		drv.optionsLast = drv.frames;
		return (u32)buttons;
	}
	if (drvGetFieldMode() == FIELD_MODE_NONE)
		return drvIsEventRunning() ? 0 : PAD_START;
	window = drvGetSysMenuWindow();
	if (window == NULL || *(s16 *)(window + WIN_MENU_ROWS) <= SYSMENU_ROW_CONFIG)
		return 0;
	return *(s16 *)(window + WIN_MENU_CURSOR) != SYSMENU_ROW_CONFIG ? PAD_DOWN : PAD_CIRCLE;
}

/* Keys, queue: the next press of the words at *NEXT, one per BATTLE_PRESS_EVERY frames from the item start. */
static u32 drvGetKeysButtons(const char **next) {
	const char *p;
	s32 buttons;
	if ((drv.frames - drv.itemStart) % BATTLE_PRESS_EVERY != 0 || drv.frames == drv.itemStart)
		return 0;
	if (drv.keysLeft == 0) {
		if (**next == '\0')
			return 0;
		p = drvParseButtons(*next, drvButtons, sizeof(drvButtons) / sizeof(drvButtons[0]), &buttons);
		drv.keysLeft = 1;
		if (p != NULL && *p == '*')
			p = drvParseInt(p + 1, &drv.keysLeft);
		if (p == NULL) {
			*next += drvStrLen(*next);
			drv.keysLeft = 0;
			return 0;
		}
		while (drvIsSpace(*p))
			p++;
		*next = p;
		drv.keysButtons = (u32)buttons;
	}
	if (drv.keysLeft <= 0) {
		drv.keysLeft = 0;
		return 0;
	}
	drv.keysLeft--;
	drv.optionsLast = drv.frames;
	return drv.keysButtons;
}

/* Queue: appends WORDS to the presses of the next scene item. */
static void drvAppendQueue(const char *words) {
	u32 n = drvStrLen(drv.queue);
	if (n != 0 && n + 1 < QUEUE_MAX)
		drv.queue[n++] = ' ';
	while (*words != '\0' && n + 1 < QUEUE_MAX)
		drv.queue[n++] = *words++;
	drv.queue[n] = '\0';
}

/* Name entry for the rooms walk, steered by the entry's own state: a message takes circle, a letter at the slot's
   column takes circle once the grid cursor reaches it, then START moves to the confirm button and circle takes the
   name. A fixed press pattern stalls when the entry opens behind a message or the grid is on another column. */
static u32 drvGetRoomNameButtons(const u8 *work, bool *cleared) {
	const u8 *msg = *(const u8 *const *)(work + NAM_MSG_TASK);
	s32 len = *(const s16 *)(work + NAM_NAME_LEN);
	s32 inGrid = *(const u16 *)(work + NAM_IN_GRID);
	s32 col = *(const s16 *)(work + NAM_GRID_COL);
	s32 target = *(const s32 *)(work + NAM_HUMAN_ID) & 7;
	if (msg != NULL && drvIsGameAddress(msg))
		return PAD_CIRCLE;
	/* The English disc prefills the slot's current name; taken as is it repeats the previous slot's and the game
	   refuses the duplicate. Delete it, then type the slot's own letter. */
	if (!*cleared) {
		if (len > 0)
			return PAD_CROSS;
		*cleared = true;
	}
	if (len > 0)
		return inGrid ? PAD_START : PAD_CIRCLE;
	if (!inGrid)
		return PAD_RIGHT;
	return col == target ? PAD_CIRCLE : PAD_RIGHT;
}

/* Name entry under circle presses: right to the n-th letter for the n-th name (the game refuses a name already
   given), circle types it, then START to the end button and circle, which takes the name. */
static u32 drvGetNameButtons(void) {
	u32 every = drv.pressEvery != 0 ? drv.pressEvery : BATTLE_PRESS_EVERY;
	u32 step = drv.frames - drv.namingStart;
	if (step < NAME_SETTLE || step % every != 0)
		return 0;
	step = (step - NAME_SETTLE) / every;
	if (step + 1 < drv.namesEntered)
		return PAD_RIGHT;
	return (step + 1 - drv.namesEntered) % 2 == 0 ? PAD_CIRCLE : PAD_START;
}

static const s32 drvRoomDx[4] = {0, 1, 0, -1};
static const s32 drvRoomDy[4] = {-1, 0, 1, 0};

static s32 drvGetRoomCell(s32 x, s32 y) {
	return x >= 0 && x < ROOM_SIZE && y >= 0 && y < ROOM_SIZE ? y * ROOM_SIZE + x : -1;
}

/* Triggers of the rooms map (drvTriggers), those on a visited cell when VISITED. */
static s32 drvCountRoomTriggers(bool visited) {
	s32 i, n = 0, c;
	for (i = 0; i < TRIGGER_COUNT; i++) {
		if (drvTriggers[i].map != drv.rooms.map) continue;
		c = drvGetRoomCell(drvTriggers[i].x, drvTriggers[i].y);
		if (!visited || (c >= 0 && (drv.rooms.cell[c] & ROOM_VISITED))) n++;
	}
	return n;
}

/* Sets the location to a dungeon cell of the rooms map, entered walking in (DIR 0-3 a quarter turn each). */
static void drvSetRoomLocation(s32 x, s32 y, s32 dir) {
	drvItem_t loc;
	loc.args[0] = SCENE_DUNGEON; loc.args[1] = drv.rooms.map;
	loc.args[2] = x; loc.args[3] = y; loc.args[4] = dir * 2;
	loc.argCount = 5;
	drvSetLocation(&loc);
}

/* The next arrival on the map whose cell no walk has visited: a maps.tsv row (drvWarps), then a trigger's cell (one
   behind a locked door or reached from another floor); false when none is left. */
static bool drvSetNextRoomArrival(void) {
	drvRooms_t *r = &drv.rooms;
	s32 c;
	for (; r->arrival < WARP_COUNT + TRIGGER_COUNT; r->arrival++) {
		s32 x, y, dir = 0;
		if (r->arrival < WARP_COUNT) {
			const drvWarp_t *w = &drvWarps[r->arrival];
			if (w->scene != SCENE_DUNGEON || w->map != r->map || w->entry != DNG_ENTRY_WALK) continue;
			x = w->x; y = w->y; dir = w->dir / 2;
		} else {
			const drvTrigger_t *t = &drvTriggers[r->arrival - WARP_COUNT];
			if (t->map != r->map) continue;
			x = t->x; y = t->y;
		}
		c = drvGetRoomCell(x, y);
		if (c < 0 || (r->cell[c] & ROOM_VISITED)) continue;
		r->arrival++;
		r->arrivals++;
		drvSetRoomLocation(x, y, dir);
		return true;
	}
	return false;
}

static void drvStartRooms(s32 map) {
	drvRooms_t *r = &drv.rooms;
	s32 i;
	for (i = 0; i < ROOM_CELLS; i++) {
		r->cell[i] = 0;
		r->tried[i] = 0;
		r->open[i] = 0;
	}
	r->map = map;
	r->arrival = 0;
	r->cells = r->returns = r->arrivals = r->events = 0;
	r->moving = r->busySeen = r->requested = r->eventRan = r->done = false;
	r->lastX = -1;
	/* The event fights on the way (a story boss) need the hero a path with battles gets. */
	drvSetHeroStats();
	drvSetHeroLevel(PATH_HERO_LEVEL);
	drvSetNextRoomArrival();
}

/* Breadth-first search from cell FROM over the moves that led on: the first direction towards the nearest cell with
   a move not yet tried, -1 when none is left. */
static s32 drvFindRoomTarget(s32 from) {
	drvRooms_t *r = &drv.rooms;
	s32 head = 0, tail = 0, i, d, c, n;
	for (i = 0; i < ROOM_CELLS; i++) r->first[i] = 0xFF;
	r->first[from] = 4;
	r->queue[tail++] = (s16)from;
	while (head < tail) {
		c = r->queue[head++];
		if (c != from && r->tried[c] != 0xF) return r->first[c];
		for (d = 0; d < 4; d++) {
			if (!(r->open[c] & (1 << d))) continue;
			n = drvGetRoomCell(c % ROOM_SIZE + drvRoomDx[d], c / ROOM_SIZE + drvRoomDy[d]);
			if (n < 0 || r->first[n] != 0xFF) continue;
			r->first[n] = (u8)(c == from ? d : r->first[c]);
			r->queue[tail++] = (s16)n;
		}
	}
	return -1;
}

/* The button that turns from facing FACE to direction DIR. */
static u32 drvGetTurnButton(s32 face, s32 dir) {
	return ((dir - face) & 3) == 3 ? PAD_LEFT : PAD_RIGHT;
}

/* Rooms: one frame of the walk. Events, signs and menus get circle every 8 frames (an event's windows the first
   option), a battle AUTO; a move off the map (an exit, a pit, a lift, an event) goes back to the cell it left. On
   the map, idle: tries each untried move of the cell (turning to face it, so each wall's sign shows), else walks
   towards the nearest cell with one, else arrives at the next unvisited arrival, else is done. */
static u32 drvRunRooms(void) {
	drvRooms_t *r = &drv.rooms;
	drvPlayer_t pl;
	s32 c, face, d, i;
	bool calm = !drvIsEventRunning() && drvGetFieldMode() == FIELD_MODE_NONE;
	bool press = drv.frames % BATTLE_PRESS_EVERY == 0;
	if (r->done || drvGetBootState() != BOOT_GAME) return 0;
	if (drvIsEventRunning() && !r->eventRan && r->events++ < ROOM_EVENT_LINES) {
		char *q = drv.line;
		u8 *ev = EVENT_WORK;
		q = drvAppendStr(q, "- rooms event ");
		q = drvAppendInt(q, *(s16 *)(ev + EVENT_WORK_FILE));
		q = drvAppendField(q, "pc", *(u16 *)(ev + EVENT_PC));
		q = drvAppendField(q, "x", r->lastX);
		q = drvAppendField(q, "y", r->lastY);
		q = drvAppendField(q, "dir", r->lastDir);
		q = drvAppendField(q, "moving", r->moving ? r->fromDir : -1);
		q = drvAppendField(q, "cells", r->cells);
		q = drvAppendField(q, "frame", (s32)drv.frames);
		*q++ = '\n';
		*q = '\0';
		drvLogWrite(drv.line);
	}
	if (drvIsEventRunning() && !r->eventRan) r->eventAt = drv.frames;
	r->eventRan = drvIsEventRunning();
	/* An event's battle runs in the event field mode. */
	if (drvGetFieldMode() == FIELD_MODE_BATTLE || drvCountFight()) return press ? drvGetBattleMenuButtons(CMD_AUTO, CMD_DEFEND, CMD_DEFEND) : 0;
	/* Name entry: a letter right of the slot's, then taken. It can run without an event, so it goes before the calm
	   split. */
	{
		const u8 *nameWork = drvGetTaskWork(ADDR_namProc);
		if (nameWork == NULL) {
			r->naming = false;
			r->nameCleared = false;
		} else if (press) {
			r->naming = true;
			return drvGetRoomNameButtons(nameWork, &r->nameCleared);
		}
	}
	/* A menu the event opens (the cathedral, a shop) takes circle forever: after a while cross backs out of it. Off
	   the map (a terminal's transfer) cross leaves the arrival's terminal, so the walk can return. */
	if (!calm) {
		bool away = SCENE_STATE[SCENE_CURRENT] != SCENE_DUNGEON || SCENE_LOCATION->map != r->map;
		if (!press) return 0;
		/* The level-up allocation screen is no menu to back out of: cross leaves its points unspent, so circle places
		   them and answers the confirm window. */
		if (drvGetTaskWork(ADDR_lvupProc) != NULL) return PAD_CIRCLE;
		/* No event: a circle as an event ended opened the field menu (or START the system menu); cross closes it. */
		if (!r->eventRan) return PAD_CROSS;
		return away || drv.frames - r->eventAt > ROOM_EVENT_MENU ? PAD_CROSS : PAD_CIRCLE;
	}
	if (!drvGetPlayer(&pl)) return 0;
	if (!pl.idle) {
		if (r->moving) r->busySeen = true;
		return drv.frames - r->idleAt > ROOM_STALL && press ? PAD_CIRCLE : 0;
	}
	r->idleAt = drv.frames;
	if (pl.scene != SCENE_DUNGEON || pl.map != r->map) {
		/* An exit, pit, lift or event took the player off the map: that move counts as tried, then back. */
		if (r->requested) return 0;
		if (r->moving) {
			c = drvGetRoomCell(r->fromX, r->fromY);
			if (c >= 0) r->tried[c] |= (u8)(1 << r->fromDir);
			r->moving = false;
		}
		if (r->returns++ >= ROOM_RETURNS_MAX || r->lastX < 0) {
			r->done = true;
			return 0;
		}
		drvSetRoomLocation(r->lastX, r->lastY, r->lastDir);
		r->requested = drvRequestLocation();
		return 0;
	}
	r->requested = false;
	gameSetEventBit(EVENT_BIT_NO_ENCOUNT);
	/* Damage floors and fights wear the hero down, and his death ends the game: heal him as a player would. */
	gameFillHp(JOIN_HERO);
	face = (pl.dir >> 10) & 3;
	c = drvGetRoomCell(pl.x, pl.y);
	if (c < 0) {
		r->done = true;
		return 0;
	}
	if (r->moving) {
		s32 from = drvGetRoomCell(r->fromX, r->fromY);
		if (pl.x == r->fromX && pl.y == r->fromY && !r->busySeen && drv.frames - r->pressAt < ROOM_PRESS_WAIT)
			return PAD_UP;
		if (pl.x == r->fromX && pl.y == r->fromY && r->busySeen && gameCheckMove(DNG_MOVE_FORWARD, DNG_WORK) > DNG_MOVE_WALL &&
		    drv.frames - r->pressAt < 2 * ROOM_PRESS_WAIT) {
			/* a door opened: the next press walks through */
			r->busySeen = false;
			return PAD_UP;
		}
		r->moving = false;
		if (from >= 0) {
			r->tried[from] |= (u8)(1 << r->fromDir);
			if (pl.x == r->fromX + drvRoomDx[r->fromDir] && pl.y == r->fromY + drvRoomDy[r->fromDir]) {
				r->open[from] |= (u8)(1 << r->fromDir);
				r->open[c] |= (u8)(1 << ((r->fromDir + 2) & 3));
				r->tried[c] |= (u8)(1 << ((r->fromDir + 2) & 3));
			} else if (c == from) {
				/* A step event sent the player back (a guard, a barrier): the way is shut from this side, even when
				   an earlier walk came through it the other way. */
				r->open[from] &= (u8)~(1 << r->fromDir);
			}
		}
	}
	if (!(r->cell[c] & ROOM_VISITED)) {
		r->cell[c] |= ROOM_VISITED;
		r->cells++;
	}
	r->lastX = pl.x; r->lastY = pl.y; r->lastDir = face;
	/* An untried move of this cell, the facing one first. */
	d = -1;
	for (i = 0; i < 4 && d < 0; i++)
		if (!(r->tried[c] & (1 << ((face + i) & 3)))) d = (face + i) & 3;
	if (d >= 0 && d != face) return drvGetTurnButton(face, d);
	if (d >= 0) {
		if (gameCheckMove(DNG_MOVE_FORWARD, DNG_WORK) == DNG_MOVE_WALL) {
			r->tried[c] |= (u8)(1 << d);
			return 0;
		}
		r->moving = true;
		r->busySeen = false;
		r->fromX = pl.x; r->fromY = pl.y; r->fromDir = d;
		r->pressAt = drv.frames;
		return PAD_UP;
	}
	d = drvFindRoomTarget(c);
	if (d >= 0 && d != face) return drvGetTurnButton(face, d);
	if (d >= 0) {
		r->moving = true;
		r->busySeen = false;
		r->fromX = pl.x; r->fromY = pl.y; r->fromDir = d;
		r->pressAt = drv.frames;
		return PAD_UP;
	}
	if (drvSetNextRoomArrival()) {
		r->requested = drvRequestLocation();
		return 0;
	}
	r->done = true;
	return 0;
}

/* The event work whose window the answers item answers: the talk script's, else the field event's once the item's
   path (an event's caller) is done; NULL when none runs. */
static u8 *drvGetAnswerWork(void) {
	if (drv.item.kind == ITEM_TALK)
		return drv.talkWork;
	if (drv.item.kind == ITEM_EVENT && drvGetPath() == NULL && drvIsEventRunning())
		return EVENT_WORK;
	return NULL;
}

/* True while WORK's command waits in a yes/no or choice window; the window's cursor in *CURSOR. A talk script (mode
   EVENT_MODE_TALK) runs the talk command table, with other opcodes for its windows. */
static bool drvIsWindowOpen(const u8 *work, s32 *cursor) {
	u32 op = *(u16 *)(work + EVENT_CMD) + 0x40;
	gameTask_t *win = *(gameTask_t **)(work + EVENT_CMD_TASK);
	bool talk = *(u16 *)(work + EVENT_MODE) == EVENT_MODE_TALK;
	if (talk ? op != TALK_OP_YESNO && op != TALK_OP_SELECT : op != EVENT_OP_YESNO && op != EVENT_OP_CHOICE)
		return false;
	if (*(u32 *)(work + EVENT_CMD_STEP) != 1 || !drvIsGameAddress(win) || win->work == NULL)
		return false;
	*cursor = ((s16 *)win->work)[talk && op == TALK_OP_SELECT ? SELECT_CURSOR : WINDOW_CURSOR];
	return true;
}

/* Answer of a window past the answers text: 'y' the first time, 'n' when the same window opens again, so a talk
   that asks again after a yes (more to give, another try) ends. */
static char drvGetLaterAnswer(const u8 *work) {
	u32 key = (u32)*(u16 *)(work + EVENT_WORK_FILE) << 16 | *(u16 *)(work + EVENT_PC);
	s32 i;
	for (i = 0; i < drv.windowSeenCount; i++)
		if (drv.windowSeen[i] == key)
			return 'n';
	if (drv.windowSeenCount < WINDOW_SEEN_MAX)
		drv.windowSeen[drv.windowSeenCount++] = key;
	return 'y';
}

/* Row for a window that opens again: 0 the first time at its file and pc, then one row further each time, up to the
   last row. */
static s32 drvGetRepeatRow(const u8 *work) {
	u32 key = (u32)*(u16 *)(work + EVENT_WORK_FILE) << 16 | *(u16 *)(work + EVENT_PC);
	u32 op = *(u16 *)(work + EVENT_CMD) + 0x40;
	s32 rows = op == EVENT_OP_CHOICE ? *(s32 *)(work + EVENT_CHOICE_LAST) + 1 : 2;
	s32 seen = 0;
	for (s32 i = 0; i < drv.windowSeenCount; i++)
		if (drv.windowSeen[i] == key)
			seen++;
	if (drv.windowSeenCount < WINDOW_SEEN_MAX)
		drv.windowSeen[drv.windowSeenCount++] = key;
	return seen < rows - 1 ? seen : rows - 1;
}

/* Answers item: moves the open window's cursor to the answer ('y' 0, 'n' 1, a digit that option; 'y' once the text is
   used up) and logs `- window N file=F pc=PC answer=A frame=F` as it opens. -1 when no window waits or the cursor is
   on the answer (the item's presses confirm it), else the buttons of this frame. */
static s32 drvGetAnswerButtons(void) {
	u8 *work = drvGetAnswerWork();
	s32 cursor, answer;
	char a, *p = drv.line;
	bool open = work != NULL && drvIsWindowOpen(work, &cursor);
	if (open && !drv.answerOpen) {
		drv.answered++;
		drv.answer = drv.answered <= (s32)drvStrLen(drv.answers) ? drv.answers[drv.answered - 1] : drvGetLaterAnswer(work);
	}
	drv.answerOpen = open;
	if (!open) return -1;
	a = drv.answer;
	answer = a == 'n' ? 1 : (a >= '0' && a <= '9') ? a - '0' : 0;
	if (drv.answered != drv.answeredLogged) {
		drv.answeredLogged = drv.answered;
		p = drvAppendStr(p, "- window ");
		p = drvAppendInt(p, drv.answered);
		p = drvAppendField(p, "file", *(s16 *)(work + EVENT_WORK_FILE));
		p = drvAppendField(p, "pc", *(u16 *)(work + EVENT_PC));
		p = drvAppendField(p, "answer", answer);
		p = drvAppendField(p, "frame", (s32)drv.frames);
		*p++ = '\n';
		*p = '\0';
		drvLogWrite(drv.line);
	}
	if (cursor == answer) return -1;
	if (drv.frames % BATTLE_PRESS_EVERY != 0) return 0;
	return (s32)(answer > cursor ? PAD_DOWN : PAD_UP);
}

/* Fusion: the uniWork_t of the running cathedral command, else NULL. */
static u8 *drvGetFusionWork(void) {
	u8 *ev = EVENT_WORK;
	if (ev == NULL || !drvIsEventRunning() || *(u16 *)(ev + EVENT_CMD) + 0x40 != EVENT_OP_CODE_T ||
	    *(s32 *)(ev + EVENT_WORK_ARGS) != CODE_T_FUSION)
		return NULL;
	u8 *uni = *(u8 **)(ev + EVENT_CMD_TASK);
	return drvIsGameAddress(uni) ? uni : NULL;
}

/* Fusion: logs `- fusion row state pick cursor count noresult mode picks result frame` when uniProc's or the pick
   list's state changes. */
static void drvLogFusion(const u8 *uni) {
	const u8 *sel = uni + UNI_SELECT, *work = FUSION_WORK;
	s32 key = uni[UNI_STATE] << 8 | sel[SEL_STATE];
	char *p = drv.line;
	if (key == drv.fusion.logged)
		return;
	drv.fusion.logged = key;
	if (sel[SEL_STATE] == SEL_STATE_BACK)
		drv.fusion.moveOn = true;
	p = drvAppendStr(p, "- fusion");
	p = drvAppendField(p, "row", drv.fusion.row);
	p = drvAppendField(p, "state", uni[UNI_STATE]);
	p = drvAppendField(p, "pick", sel[SEL_STATE]);
	p = drvAppendField(p, "cursor", *(const s16 *)(sel + SEL_CURSOR));
	p = drvAppendField(p, "count", sel[SEL_COUNT]);
	p = drvAppendField(p, "noresult", *(const u16 *)(sel + SEL_NO_RESULT));
	if (drvIsGameAddress(work)) {
		p = drvAppendField(p, "mode", *(const s32 *)(work + FUSION_MODE));
		p = drvAppendField(p, "picks", *(const s32 *)(work + FUSION_PICKS));
		p = drvAppendField(p, "result", *(const s32 *)(work + FUSION_RESULT));
	}
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Fusion: the top menu takes the row (UNI_TOP_LEAVE after the fusion); each pick list moves down to a row with a
   result (past the row of a refused result) and takes it, or backs out once it has gone round without one; the yes/no
   answers yes and circle the rest (messages, the result). */
static u32 drvGetFusionButtons(u8 *uni) {
	u8 *sel = uni + UNI_SELECT;
	gameTask_t *top;
	s32 target, index, cursor, count;
	drvLogFusion(uni);
	if (uni[UNI_STATE] >= UNI_STATE_FUSE && uni[UNI_STATE] <= UNI_STATE_FUSE_END)
		drv.fusion.fused = true;
	if (drv.frames % BATTLE_PRESS_EVERY != 0)
		return 0;
	if (uni[UNI_STATE] == UNI_STATE_TOP) {
		top = *(gameTask_t **)(uni + UNI_TOP_MENU);
		if (!drvIsGameAddress(top) || top->work == NULL)
			return 0;
		target = drv.fusion.fused ? UNI_TOP_LEAVE : drv.fusion.row;
		index = *(s16 *)(top->work + WIN_PAIR_INDEX);
		if (index / UNI_TOP_COLUMN_ROWS != target / UNI_TOP_COLUMN_ROWS)
			return index < target ? PAD_RIGHT : PAD_LEFT;
		if (index != target)
			return index < target ? PAD_DOWN : PAD_UP;
		return PAD_CIRCLE;
	}
	if (uni[UNI_STATE] == UNI_STATE_SELECT && sel[SEL_STATE] < SEL_STATE_CONFIRM &&
	    *(gameTask_t **)(sel + SEL_STAT) == NULL) {
		cursor = *(s16 *)(sel + SEL_CURSOR);
		count = sel[SEL_COUNT];
		if (drv.fusion.moveOn) {
			drv.fusion.moveOn = false;
			drv.fusion.downs++;
			return PAD_DOWN;
		}
		if (cursor >= 0 && cursor < SEL_NO_RESULT_ROWS && (*(u16 *)(sel + SEL_NO_RESULT) >> cursor & 1) == 0) {
			drv.fusion.downs = 0;
			return PAD_CIRCLE;
		}
		if (drv.fusion.downs++ <= count)
			return PAD_DOWN;
		drv.fusion.downs = 0;
		return PAD_CROSS;
	}
	if (uni[UNI_STATE] == UNI_STATE_SELECT && sel[SEL_STATE] == SEL_STATE_ASK) {
		gameTask_t *talk = UNI_TALK_TASK, *yesNo;
		if (!drvIsGameAddress(talk) || talk->work == NULL)
			return 0;
		yesNo = *(gameTask_t **)(talk->work + UNI_TALK_YESNO);
		if (!drvIsGameAddress(yesNo) || yesNo->work == NULL)
			return 0;
		return ((s16 *)yesNo->work)[WINDOW_CURSOR] != 0 ? PAD_UP : PAD_CIRCLE;
	}
	return PAD_CIRCLE;
}

/* Shop: the shopWork_t of the running event's shop (op 59), else NULL. */
static u8 *drvGetShopWork(void) {
	gameTask_t *menu = drvGetEventMenu();
	if (menu == NULL || *(u16 *)(EVENT_WORK + EVENT_CMD) + 0x40 != EVENT_OP_SHOP || !drvIsGameAddress(menu->work))
		return NULL;
	return menu->work;
}

/* The work of TASK, a running shop window, else NULL. */
static u8 *drvGetShopTaskWork(const u8 *shop, s32 offset) {
	gameTask_t *task = *(gameTask_t *const *)(shop + offset);
	return drvIsGameAddress(task) && task->status == 1 && drvIsGameAddress(task->work) ? task->work : NULL;
}

/* The winMenuWork_t of a shop window whose work holds its menu task at OFFSET, else NULL. */
static const u8 *drvGetShopMenu(const u8 *work, s32 offset) {
	gameTask_t *task = work != NULL ? *(gameTask_t *const *)(work + offset) : NULL;
	return drvIsGameAddress(task) && drvIsGameAddress(task->work) ? task->work : NULL;
}

/* Shop: logs `- shop mode step item qty count worn macca frame` when the step changes. */
static void drvLogShop(const u8 *shop) {
	s32 key = *(const s16 *)(shop + SHOP_MODE) << 8 | *(const s16 *)(shop + SHOP_STEP);
	s32 item = *(const s32 *)(shop + SHOP_ITEM);
	char *p = drv.line;
	if (key == drv.shop.logged)
		return;
	drv.shop.logged = key;
	p = drvAppendStr(p, "- shop");
	p = drvAppendField(p, "mode", key >> 8);
	p = drvAppendField(p, "step", key & 0xFF);
	p = drvAppendField(p, "item", item);
	p = drvAppendField(p, "qty", *(const s32 *)(shop + SHOP_QTY));
	if (item >= 0 && item < ITEM_ID_COUNT) {
		p = drvAppendField(p, "count", gameGetItemCount(item));
		p = drvAppendField(p, "worn", gameGetEquipCount(0, item));
	}
	p = drvAppendField(p, "macca", PARTY_MACCA);
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* The message box (task at OFFSET in WORK) is open (msgIsClosed false). */
static bool drvIsMsgBoxOpen(const u8 *work, s32 offset) {
	const u8 *box = drvGetShopTaskWork(work, offset);
	return box != NULL && *(const u16 *)(box + SHOP_MSG_BOX_STATE) != SHOP_MSG_BOX_CLOSED;
}

/* The message box's page waits for a button (msgPrintProc shows the arrow); some messages close by themselves. */
static bool drvIsMsgBoxWaiting(const u8 *work, s32 offset) {
	const u8 *box, *text;
	const gameTask_t *cursor;
	if (!drvIsMsgBoxOpen(work, offset))
		return false;
	box = drvGetShopTaskWork(work, offset);
	text = drvGetShopTaskWork(box, SHOP_MSG_BOX_TEXT);
	if (text == NULL)
		return false;
	cursor = (*(gameTask_t *const *)(box + SHOP_MSG_BOX_TEXT))->func == ADDR_msgProc ? *(gameTask_t *const *)(text + MSG_CURSOR)
	                                                                                 : *(gameTask_t *const *)(text + MSG_CURSOR_EN);
	return drvIsGameAddress(cursor) && cursor->visible == 1;
}

/* Shop: the top menu row whose option is OPTION, else the last row (leave). */
static s32 drvFindShopOption(const u8 *topWork, s32 option) {
	const u8 *options = *(u8 *const *)(topWork + SHOP_MENU_OPTIONS);
	s32 count = *(const s16 *)(topWork + SHOP_MENU_COUNT);
	for (s32 row = 0; row < count && drvIsGameAddress(options); row++)
		if (options[row] == option) return row;
	return count - 1;
}

/* Shop: the list row holding ITEM, else -1. */
static s32 drvFindShopListRow(const u8 *list, s32 item) {
	for (s32 row = 0; row < *(const s16 *)(list + SHOP_LIST_COUNT); row++)
		if (list[SHOP_LIST_ITEMS + row] == item) return row;
	return -1;
}

/* Shop: the buttons of a player who buys one of each row (each for the next member of the member list), sells
   each plan entry (ITEM COUNT) and leaves. The antique dealer's list is looked at row by row the same way. Yes on
   each yes/no, circle on the messages. Steps move on by the shop's own state, one press per 8 frames. */
static u32 drvGetShopButtons(u8 *shop) {
	s32 mode = *(s16 *)(shop + SHOP_MODE);
	const u8 *active = *(u8 **)(shop + SHOP_ACTIVE_MENU);
	const u8 *top = drvGetShopTaskWork(shop, SHOP_MENU), *list = drvGetShopTaskWork(shop, SHOP_LIST);
	const u8 *party = drvGetShopTaskWork(shop, SHOP_PARTY_LIST), *holders = drvGetShopTaskWork(shop, SHOP_HOLDER_LIST);
	const u8 *menu;
	s32 cursor, row;
	drvLogShop(shop);
	if (drv.shop.buyPending && !(mode == SHOP_MODE_BUY && list != NULL && active == drvGetShopMenu(list, SHOP_LIST_MENU))) {
		drv.shop.buyPending = false;
		drv.shop.buyRow++;
	}
	if (mode == SHOP_MODE_SELL && *(s16 *)(shop + SHOP_STEP) == SHOP_STEP_SELL_MSG)
		drv.shop.sellCapped = true;
	if (mode == SHOP_MODE_TOP && *(s16 *)(shop + SHOP_STEP) == SHOP_STEP_TOP_MSG)
		drv.shop.sellsDone = true;
	/* Step 0 waits for a message (the greeting) before it opens its windows; 2 and up close them. */
	if (drv.frames % BATTLE_PRESS_EVERY != 0 || *(u16 *)(shop + SHOP_STEP_INIT) > 1)
		return 0;
	if (*(u16 *)(shop + SHOP_STEP_INIT) == 0)
		return drvIsMsgBoxWaiting(shop, SHOP_MSG_BOX) ? PAD_CIRCLE : 0;
	if (*(s16 *)(shop + SHOP_INPUT_KIND) == 1) {
		menu = drvGetShopTaskWork(shop, SHOP_YES_NO);
		return menu != NULL && *(const s16 *)(menu + WIN_MENU_CURSOR) != 0 ? PAD_UP : PAD_CIRCLE;
	}
	if (active == NULL) {
		/* The quantity box: to the plan's count (the money cap may stop it short), then circle. Back to the list
		   when the sale of the entry before came back to it (a cursed sword's message). */
		if (mode == SHOP_MODE_SELL && *(s16 *)(shop + SHOP_STEP) == SHOP_STEP_SELL_QTY) {
			s32 qty = *(s32 *)(shop + SHOP_QTY), want;
			if (drv.shop.sellIndex >= drv.shop.sellCount || *(s32 *)(shop + SHOP_ITEM) != drv.shop.sells[drv.shop.sellIndex][0])
				return PAD_CROSS;
			want = drv.shop.sells[drv.shop.sellIndex][1];
			/* A press that left the count as it was found the box's end (fewer carried than the plan's). */
			if (qty != want && !drv.shop.sellCapped && !(drv.shop.ups > 0 && qty == drv.shop.lastQty) &&
			    drv.shop.ups++ < SHOP_QTY_PRESSES_MAX) {
				drv.shop.lastQty = qty;
				return qty < want ? PAD_UP : PAD_DOWN;
			}
			drv.shop.sellIndex++;
			drv.shop.ups = 0;
			drv.shop.sellCapped = false;
		}
		/* Back from the quantity box the sale list takes circle for its cursor's row but no move (no active menu):
		   out to the top menu, whose SELL opens it again. */
		if (mode == SHOP_MODE_SELL && *(s16 *)(shop + SHOP_STEP) == SHOP_STEP_SELL_LIST)
			return PAD_CROSS;
		return PAD_CIRCLE;
	}
	if (top != NULL && active == drvGetShopMenu(top, 0)) {
		s32 option = !drv.shop.buysDone ? SHOP_OPTION_BUY : !drv.shop.sellsDone ? SHOP_OPTION_SELL : -1;
		row = drvFindShopOption(top, option);
		cursor = *(const s16 *)(active + WIN_MENU_CURSOR);
		/* The antique dealer's second row is a message: taken once, it counts as the sales. */
		if (*(u32 *)(shop + SHOP_IS_ANTIQUE) != 0 && option == SHOP_OPTION_SELL && cursor == row)
			drv.shop.sellsDone = true;
		return drvMoveCursor(cursor, row, PAD_UP, PAD_DOWN);
	}
	if (party != NULL && active == drvGetShopMenu(party, 0)) {
		if (drv.shop.buysDone) return PAD_CROSS;
		drv.shop.members = *(const s16 *)(party + SHOP_PARTY_COUNT);
		drv.shop.member = drv.shop.buyRow % drv.shop.members;
		return drvMoveCursor(*(const s16 *)(active + WIN_MENU_CURSOR), drv.shop.member, PAD_UP, PAD_DOWN);
	}
	if (holders != NULL && active == drvGetShopMenu(holders, 0)) {
		cursor = *(const s16 *)(active + WIN_MENU_CURSOR);
		if (cursor >= 0 && cursor < *(const s16 *)(holders + SHOP_HOLDER_COUNT) &&
		    *(const u32 *)(holders + SHOP_HOLDER_ROWS + cursor * SHOP_HOLDER_ROW_SIZE) == 0)
			return PAD_CIRCLE;
		return PAD_DOWN;
	}
	if (list != NULL && active == drvGetShopMenu(list, SHOP_LIST_MENU)) {
		cursor = *(const s16 *)(active + WIN_MENU_CURSOR);
		if (mode == SHOP_MODE_SELL) {
			while (drv.shop.sellIndex < drv.shop.sellCount &&
			       (row = drvFindShopListRow(list, drv.shop.sells[drv.shop.sellIndex][0])) < 0)
				drv.shop.sellIndex++;
			if (drv.shop.sellIndex >= drv.shop.sellCount) {
				drv.shop.sellsDone = true;
				return PAD_CROSS;
			}
			return drvMoveCursor(cursor, row, PAD_UP, PAD_DOWN);
		}
		if (drv.shop.buyRow >= *(const s16 *)(list + SHOP_LIST_COUNT)) {
			drv.shop.buysDone = true;
			return PAD_CROSS;
		}
		/* Each row is bought for the next member: back to the member list for another. */
		if (drv.shop.members > 1 && drv.shop.buyRow % drv.shop.members != drv.shop.member)
			return PAD_CROSS;
		if (cursor == drv.shop.buyRow)
			drv.shop.buyPending = true;
		return drvMoveCursor(cursor, drv.shop.buyRow, PAD_UP, PAD_DOWN);
	}
	return PAD_CIRCLE;
}

static u8 *drvGetRagWork(void) {
	gameTask_t *menu = drvGetEventMenu();
	if (menu == NULL || *(u16 *)(EVENT_WORK + EVENT_CMD) + 0x40 != EVENT_OP_RAG || !drvIsGameAddress(menu->work))
		return NULL;
	return menu->work;
}

/* Rag: the spirits whose gems hold every gem bit of MASK. */
static s32 drvCountSpirits(u32 mask) {
	s32 count = 0;
	for (s32 s = 0; s < RAG_SPIRITS; s++)
		count += (RAG_SPIRIT_GEMS[s] & mask) == mask;
	return count;
}

/* Rag: the first gem that makes no spirit with the gems of MASK. */
static s32 drvFindMismatchGem(u32 mask) {
	for (s32 g = 0; g < RAG_GEMS; g++)
		if (drvCountSpirits(mask | 1u << g) == 0) return RAG_GEM_FIRST + g;
	return -1;
}

/* Rag: the gem picks of trade ENTRY. A spirit's 3 gems; the first spirit's also try a gem that fits none after its
   first and its second gem (no match, reselect). */
static void drvSetRagPicks(s32 entry) {
	u32 mask, picked = 0;
	s32 n = 0, wrong;
	if (entry < RAG_ITEM_TRADES) {
		drv.rag.picks[n++] = RAG_GEM_FIRST + entry % RAG_GEMS;
	} else {
		mask = RAG_SPIRIT_GEMS[drvRagSpirits[entry - RAG_ITEM_TRADES]];
		for (s32 g = 0; g < RAG_GEMS; g++) {
			if (!(mask & 1u << g)) continue;
			if (entry == RAG_ITEM_TRADES && picked != 0 && n < RAG_PICKS_MAX - 1 && (wrong = drvFindMismatchGem(picked)) >= 0)
				drv.rag.picks[n++] = wrong;
			drv.rag.picks[n++] = RAG_GEM_FIRST + g;
			picked |= 1u << g;
		}
	}
	drv.rag.pickCount = n;
	drv.rag.pick = 0;
	drv.rag.pendingKey = -1;
}

/* Rag: logs `- rag mode step entry pick gems frame` when the step changes. */
static void drvLogRag(const u8 *rag, s32 key) {
	char *p = drv.line;
	if (key == drv.rag.logged)
		return;
	drv.rag.logged = key;
	p = drvAppendStr(p, "- rag");
	p = drvAppendField(p, "mode", key >> 8);
	p = drvAppendField(p, "step", key & 0xFF);
	p = drvAppendField(p, "entry", drv.rag.entry);
	p = drvAppendField(p, "pick", drv.rag.pick);
	p = drvAppendField(p, "gems", *(const s16 *)(rag + RAG_GEM_COUNT));
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Rag: the buttons of a player who makes each trade of drvRagTrades from the top menu, picks its gems in the gem
   list, says yes, backs out with cross once the picks are used up (no room, an ally already) and leaves. */
static u32 drvGetRagButtons(u8 *rag) {
	s32 mode = *(s16 *)(rag + RAG_MODE), key = mode << 8 | *(s16 *)(rag + RAG_STEP);
	const u8 *active = *(u8 **)(rag + RAG_ACTIVE_MENU), *list = drvGetShopTaskWork(rag, RAG_LIST), *menu;
	s32 cursor, row, index;
	drvLogRag(rag, key);
	if (drv.rag.pendingKey >= 0 && key != drv.rag.pendingKey) {
		drv.rag.pendingKey = -1;
		drv.rag.pick++;
	}
	if (key == (RAG_MODE_TOP << 8 | RAG_STEP_TOP_MENU)) {
		if (drv.rag.started && drv.rag.left) {
			drv.rag.entry++;
			drv.rag.started = drv.rag.left = false;
		}
	} else if (drv.rag.started)
		drv.rag.left = true;
	if (drv.frames % BATTLE_PRESS_EVERY != 0)
		return 0;
	/* ragProc runs no step while its message box is open. */
	if (drvIsMsgBoxOpen(rag, RAG_MSG_BOX))
		return drvIsMsgBoxWaiting(rag, RAG_MSG_BOX) ? PAD_CIRCLE : 0;
	if (*(u16 *)(rag + RAG_STEP_INIT) != 1)
		return 0;
	if (*(s16 *)(rag + RAG_INPUT_KIND) == 1) {
		menu = drvGetShopTaskWork(rag, RAG_YES_NO);
		return menu != NULL && *(const s16 *)(menu + WIN_MENU_CURSOR) != 0 ? PAD_UP : PAD_CIRCLE;
	}
	menu = drvGetShopTaskWork(rag, RAG_MENU);
	if (key == (RAG_MODE_TOP << 8 | RAG_STEP_TOP_MENU) && menu != NULL && active == menu) {
		row = drv.rag.entry < RAG_ITEM_TRADES ? RAG_ROW_ITEM : drv.rag.entry < RAG_TRADES ? RAG_ROW_SPIRIT : RAG_ROW_LEAVE;
		cursor = *(const s16 *)(active + WIN_MENU_CURSOR);
		if (cursor == row && row != RAG_ROW_LEAVE && !drv.rag.started) {
			drv.rag.started = true;
			drvSetRagPicks(drv.rag.entry);
		}
		return drvMoveCursor(cursor, row, PAD_UP, PAD_DOWN);
	}
	if (list != NULL && (mode == RAG_MODE_ITEM || mode == RAG_MODE_SPIRIT) &&
	    (active == drvGetShopMenu(list, RAG_LIST_LEFT_MENU) || active == drvGetShopMenu(list, RAG_LIST_RIGHT_MENU))) {
		if (drv.rag.pick >= drv.rag.pickCount)
			return PAD_CROSS;
		for (index = 0; index < RAG_GEMS; index++)
			if (((const s32 *)(list + RAG_LIST_GEMS))[index] == drv.rag.picks[drv.rag.pick]) break;
		if (index == RAG_GEMS)
			return PAD_CROSS;
		if ((s32)(*(const u32 *)(list + RAG_LIST_RIGHT_ACTIVE) != 0) != index % 2)
			return index % 2 != 0 ? PAD_RIGHT : PAD_LEFT;
		cursor = *(const s16 *)(active + WIN_MENU_CURSOR);
		if (cursor == index / 2)
			drv.rag.pendingKey = key;
		return drvMoveCursor(cursor, index / 2, PAD_UP, PAD_DOWN);
	}
	return PAD_CIRCLE;
}

/* Logs `- campitem WHAT item=I VALUE=V frame=F`. */
static void drvLogCampItem(const char *what, const char *name, s32 value) {
	char *p = drvAppendStr(drv.line, "- campitem ");
	p = drvAppendStr(p, what);
	p = drvAppendField(p, "item", drv.item.args[0]);
	p = drvAppendField(p, name, value);
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* The row of the camp item list (menu work W) whose id is ID (an item, or a member of the party list), or -1. */
static s32 drvFindCampRow(const u8 *work, const u8 *w, s32 id) {
	const u8 *ids = work + CAMP_ITEM_LIST_IDS;
	for (s32 row = 0; row < *(const s16 *)(w + WIN_MENU_ROWS); row++)
		if (ids[row] == id) return row;
	return -1;
}

/* Campitem: circle opens the camp on the idle field; the top menu's ITEM tab, its USE row, the item's row of the list,
   the target's row of the party list, circle through the messages. Once the item is used (its count drops) or the
   game refuses it, cross leaves each menu until the camp closes. */
static u32 drvRunCampItem(void) {
	gameTask_t *menu;
	const u8 *work, *w;
	s32 proc, step, row;
	if (drv.frames % BATTLE_PRESS_EVERY != 0) return 0;
	if (!drv.useDone && gameGetItemCount(drv.item.args[0]) < drv.useCount) {
		drv.useDone = true;
		drvLogCampItem("used", "count", gameGetItemCount(drv.item.args[0]));
	}
	if (!drvIsCampRunning())
		return !drv.useDone && drvGetFieldMode() == FIELD_MODE_NONE && drvIsFieldIdle() ? PAD_CIRCLE : 0;
	work = drvGetTaskWork(ADDR_Camp_Item_Proc);
	if (work == NULL) {
		menu = CAMP_MENU_TASK;
		if (!drvIsTaskRunning(ADDR_Camp_Proc) || CAMP_OPEN_STEP != 0 || !drvIsGameAddress(menu) ||
		    (w = menu->work) == NULL || *(const s16 *)(w + CMD_MENU_RESULT) != -1)
			return 0;
		if (drv.useDone) return PAD_CROSS;
		return drvMoveCursor(*(const s16 *)(w + CMD_MENU_CURSOR), CAMP_TAB_ITEM, PAD_LEFT, PAD_RIGHT);
	}
	proc = *(const s16 *)(work + CAMP_ITEM_PROC);
	step = *(const u16 *)(work + CAMP_ITEM_STEP);
	menu = *(gameTask_t *const *)(work + CAMP_ITEM_LIST_MENU);
	w = drvIsGameAddress(menu) ? menu->work : NULL;
	if (proc == CAMP_ITEM_PROC_MENU) {
		if (w == NULL) return 0;
		if (drv.useDone) return PAD_CROSS;
		return drvMoveCursor(*(const s16 *)(w + WIN_MENU_CURSOR), CAMP_ITEM_ROW_USE, PAD_UP, PAD_DOWN);
	}
	if (proc != CAMP_ITEM_PROC_USE) return 0;
	if (step == CAMP_USE_STEP_CLOSE && !drv.useDone) {
		drv.useDone = true;
		drvLogCampItem("refused", "listed", drv.campListed ? 1 : 0);
	}
	if (step == CAMP_USE_STEP_LIST && w != NULL) {
		row = drvFindCampRow(work, w, drv.item.args[0]);
		if (!drv.campListed) {
			drv.campListed = true;
			drvLogCampItem("list", "row", row);
		}
		if (drv.useDone || row < 0) return PAD_CROSS;
		return drvMoveCursor(*(const s16 *)(w + WIN_MENU_CURSOR), row, PAD_UP, PAD_DOWN);
	}
	if (step == CAMP_USE_STEP_PARTY && w != NULL) {
		row = drvFindCampRow(work, w, drv.useTarget);
		if (!drv.campTargeted) {
			drv.campTargeted = true;
			drvLogCampItem("target", "row", row);
		}
		return drvMoveCursor(*(const s16 *)(w + WIN_MENU_CURSOR), row >= 0 ? row : 0, PAD_UP, PAD_DOWN);
	}
	return drvIsMsgWinWaiting() ? PAD_CIRCLE : 0;
}

/* Saveanswers: the work of the save screen (savWork_t) while a prompt waits at savSetPrompt's subStep, the file list
   of a save or load or a yes/no window; *SHOWN once its message is shown and savTask takes input. Else NULL. */
static u8 *drvGetSavePrompt(bool *shown) {
	u8 *work = drvGetTaskWork(ADDR_savTask);
	gameTask_t *box, *prompt;
	u16 mode;
	s16 step;
	if (work == NULL || *(u16 *)(work + SAVE_SUB_STEP) != SAVE_SUB_STEP_LIST) return NULL;
	mode = *(u16 *)(work + SAVE_MODE);
	step = *(s16 *)(work + SAVE_STEP);
	switch (*(s16 *)(work + SAVE_NEXT_PROMPT)) {
	case SAVE_PROMPT_LIST:
		if (!(mode == SAVE_KIND_SAVE && step == SAVE_STEP_SAVE_SELECT) &&
		    !(mode == SAVE_KIND_LOAD && step == SAVE_STEP_SELECT))
			return NULL;
		break;
	case SAVE_PROMPT_YES_NO:
		prompt = *(gameTask_t **)(work + SAVE_PROMPT_TASK);
		if (!drvIsGameAddress(prompt) || prompt->status != 1 || prompt->work == NULL) return NULL;
		break;
	default:
		return NULL;
	}
	box = *(gameTask_t **)(work + SAVE_MSG_BOX_TASK);
	*shown = *(u32 *)(work + SAVE_INLINE_MSG) != 0 || !drvIsGameAddress(box) || box->status != 1 || box->work == NULL ||
	         *(s16 *)(box->work + (box->func == ADDR_msgProc ? MSG_BOX_DONE : MSG_BOX_DONE_EN)) != 0;
	return work;
}

/* Saveanswers: the buttons for the open save screen's prompt, one answer of saveAnswers per prompt: y or n the yes/no
   window's row, 1-4 the file list's row, x cross, s square (cursor first, then circle, every BATTLE_PRESS_EVERY
   frames). Nothing while the prompt's message runs, so no other press answers it. -1 with no prompt or no answer
   left. Logs `- save answer mode step msg answer frame`. A screen that closes with answers left ends the item
   missed. */
static s32 drvGetSaveAnswerButtons(void) {
	bool shown = false;
	u8 *work = drvGetSavePrompt(&shown), *card;
	gameTask_t *task;
	s32 cursor, target;
	u32 key;
	char *p;
	if (drvGetTaskWork(ADDR_savTask) == NULL) {
		if (drv.saveKey != SAVE_KEY_NONE && drv.saveAnswered < (s32)drvStrLen(drv.saveAnswers)) drv.saveMissed = true;
		if (drv.saveKey != SAVE_KEY_NONE) drv.saveAnswers[0] = '\0';
		drv.saveKey = SAVE_KEY_NONE;
		return -1;
	}
	if (work == NULL) return -1;
	key = (u32)*(u16 *)(work + SAVE_MODE) << 16 | *(u16 *)(work + SAVE_STEP);
	if (key != drv.saveKey) {
		if (drv.saveAnswered >= (s32)drvStrLen(drv.saveAnswers)) return -1;
		if (!shown) return 0;
		drv.saveKey = key;
		drv.saveAnswer = drv.saveAnswers[drv.saveAnswered++];
		p = drvAppendStr(drv.line, "- save answer");
		p = drvAppendField(p, "mode", *(u16 *)(work + SAVE_MODE));
		p = drvAppendField(p, "step", *(s16 *)(work + SAVE_STEP));
		p = drvAppendField(p, "msg", *(u16 *)(work + SAVE_MSG_ID));
		p = drvAppendStr(p, " answer=");
		*p++ = drv.saveAnswer;
		p = drvAppendField(p, "frame", (s32)drv.frames);
		*p++ = '\n';
		*p = '\0';
		drvLogWrite(drv.line);
	}
	if (!shown || drv.frames % BATTLE_PRESS_EVERY != 0) return 0;
	switch (drv.saveAnswer) {
	case 'x': return PAD_CROSS;
	case 's': return PAD_SQUARE;
	case 'y':
	case 'n':
		task = *(gameTask_t **)(work + SAVE_PROMPT_TASK);
		if (!drvIsGameAddress(task) || task->work == NULL) return 0;
		cursor = *(s16 *)(task->work + WIN_MENU_CURSOR);
		target = drv.saveAnswer == 'n' ? SAVE_YES_NO_NO : SAVE_YES_NO_YES;
		break;
	default:
		task = *(gameTask_t **)(work + SAVE_CARD_TASK);
		if (!drvIsGameAddress(task) || (card = task->work) == NULL) return 0;
		cursor = *(s16 *)(card + SAVE_CARD_CURSOR);
		target = drv.saveAnswer - '1';
		break;
	}
	return (s32)drvMoveCursor(cursor, target, PAD_UP, PAD_DOWN);
}

static u32 drvGetPadButtons(void) {
	const drvPath_t *path = drvGetPath();
	const u8 *prompt = drv.retryLimit >= 0 ? drvGetRetryPrompt() : NULL;
	u8 *fusion, *shop;
	s32 answer;
	if (drv.saveAnswers[0] != '\0' && (answer = drvGetSaveAnswerButtons()) >= 0)
		return (u32)answer;
	/* The soak's title QUIT row asks whether to quit; it answers no, so the run goes on. */
	if (drv.soak && drvIsQuitShown())
		return drv.quitShown % 2 == 0 ? PAD_TRIANGLE : 0;
	if (prompt != NULL)
		return drvGetRetryButtons(prompt);
	if (drv.fightOut)
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? drvGetBattleMenuButtons(CMD_FIGHT, CMD_SWORD, CMD_MEMBER_ATTACK) : 0;
	if (drv.answers[0] != '\0' && drv.phase >= PHASE_ENTERED && (answer = drvGetAnswerButtons()) >= 0)
		return (u32)answer;
	if (drvIsFieldItem(drv.item.kind) && drv.phase <= PHASE_ENTER && drvIsCampRunning())
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? PAD_CROSS : 0;
	if (drv.talkBlocksScene && drv.phase <= PHASE_ENTER && MSG_TALK_STEP != 0)
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? PAD_CIRCLE : 0;
	if (drv.item.kind == ITEM_ROOMS && drv.phase == PHASE_RUN)
		return drvRunRooms();
	if (drv.item.kind == ITEM_CAMP_ITEM && drv.phase >= PHASE_RUN)
		return drvRunCampItem();
	if (drv.fusion.row >= 0 && drv.item.kind == ITEM_EVENT && drv.phase >= PHASE_RUN && (fusion = drvGetFusionWork()) != NULL)
		return drvGetFusionButtons(fusion);
	if (drv.shop.on && drv.item.kind == ITEM_EVENT && drv.phase >= PHASE_RUN && (shop = drvGetShopWork()) != NULL)
		return drvGetShopButtons(shop);
	if (drv.rag.on && drv.item.kind == ITEM_EVENT && drv.phase >= PHASE_RUN && (shop = drvGetRagWork()) != NULL)
		return drvGetRagButtons(shop);
	if (drv.queue[0] != '\0' && drvIsSceneItem(drv.item.kind) && drv.phase == PHASE_RUN) {
		if (drv.queueNext == NULL) {
			drv.queueNext = drv.queue;
			drv.keysLeft = 0;
		}
		if (drv.keysLeft > 0 || *drv.queueNext != '\0')
			return drvGetKeysButtons(&drv.queueNext);
	}
	if (drv.item.kind == ITEM_OPTIONS && drv.phase >= PHASE_ENTERED)
		return drvGetOptionsButtons();
	if (drv.item.kind == ITEM_LOAD && drv.loadInGame && drv.phase == PHASE_ENTERED)
		return drvGetSysMenuLoadButtons();
	if (drv.item.kind == ITEM_HOLD)
		return (u32)drv.item.args[0];
	if (drv.item.kind == ITEM_KEYS)
		return drvGetKeysButtons(&drv.optionsNext);
	if (drv.item.kind == ITEM_WALK && !(drv.walking && drv.walkMoves < drv.item.args[1]))
		return 0;
	if (drv.item.kind == ITEM_WALK)
		return drv.item.patrol && drv.walkTurn ? PAD_DOWN : (u32)drv.item.args[0];
	/* Save: circle through the save screen's prompts (file 1, yes, the end message). Load: through the continue
	   screens, until the end request leads back to the title. */
	if (drv.item.kind == ITEM_SAVE || (drv.item.kind == ITEM_LOAD && drv.phase < PHASE_END && drvGetBootState() != BOOT_GAME)) {
		if (drv.phase < PHASE_ENTERED || drv.frames % BATTLE_PRESS_EVERY != 0)
			return 0;
		return drv.item.kind == ITEM_LOAD ? drvGetLoadButtons() : PAD_CIRCLE;
	}
	/* Battle: walks forward (turning right at a wall) until the encounter. */
	if ((drv.item.kind == ITEM_BATTLE || drv.item.kind == ITEM_CMD || drv.item.kind == ITEM_BATTLE_ITEM) &&
	    drv.phase == PHASE_ENTERED && drvGetFieldMode() == FIELD_MODE_NONE)
		return gameCheckMove(DNG_MOVE_FORWARD, DNG_WORK) != DNG_MOVE_WALL ? PAD_UP
		       : drv.frames % BATTLE_PRESS_EVERY == 0                     ? PAD_RIGHT
		                                                                  : 0;
	/* Battle: a message before command input that waits for a button (the party's surprise attack), pressed once
	   its text is drawn (msgWinUpdate); the others go on by themselves. */
	if ((drv.item.kind == ITEM_BATTLE || drv.item.kind == ITEM_CMD || drv.item.kind == ITEM_BATTLE_ITEM) &&
	    drv.phase == PHASE_ENTERED && drvGetFieldMode() == FIELD_MODE_BATTLE && drvIsTaskRunning(ADDR_BtMsgWaitProc))
		return drvIsMsgWinWaiting() && drv.frames % BATTLE_PRESS_EVERY == 0 ? PAD_CIRCLE : 0;
	/* A talk's encounter left running: every member attacks until it ends. */
	if (drv.item.kind == ITEM_TALK && drv.fightResult != NULL)
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? drvGetBattleMenuButtons(CMD_FIGHT, CMD_SWORD, CMD_MEMBER_ATTACK) : 0;
	/* Talk: walks forward (turning right at a wall) until the encounter, then picks TALK. */
	if (drv.item.kind == ITEM_TALK && drv.phase == PHASE_ENTERED) {
		drvPlayer_t pl;
		if (drvGetFieldMode() == FIELD_MODE_NONE && !drvIsEventRunning() && SCENE_STATE[SCENE_CURRENT] == SCENE_DUNGEON) {
			/* A prompt the walk stepped into (stairs): NO, as a player would. */
			if (drvGetPlayer(&pl) && !pl.idle)
				return drv.frames - drv.walkIdleAt > ROOM_STALL && drv.frames % BATTLE_PRESS_EVERY == 0 ? PAD_CROSS : 0;
			drv.walkIdleAt = drv.frames;
			return gameCheckMove(DNG_MOVE_FORWARD, DNG_WORK) != DNG_MOVE_WALL ? PAD_UP
			       : drv.frames % BATTLE_PRESS_EVERY == 0                     ? PAD_RIGHT
			                                                                  : 0;
		}
		if (drvGetFieldMode() == FIELD_MODE_BATTLE)
			return drv.frames % BATTLE_PRESS_EVERY == 0 ? drvGetBattleMenuButtons(CMD_TALK, CMD_DEFEND, CMD_DEFEND) : 0;
		/* A sign the walk turned to (a terminal) opened its event: leave it as a player would. */
		if (drv.talkWork == NULL && drvIsEventRunning())
			return drv.frames % BATTLE_PRESS_EVERY == 0 ? PAD_CROSS : 0;
		return 0;
	}
	/* Boss: the trigger event's messages, windows and fights up to the boss fight. Event with a caller: the same up
	   to the procedure, and in the battle after the path's won fights every member defends. Field items: an arrival
	   event's messages. */
	/* Event with a caller, once in its procedure: the procedure's battle is fought to the end, every member attacking
	   (the member menus keep the DEFEND of the rounds before). */
	if (drv.item.kind == ITEM_EVENT && drv.caller != NULL && drv.caller->battle && drv.reached >= 0 && drvCountFight())
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? drvGetBattleMenuButtons(CMD_FIGHT, CMD_SWORD, CMD_MEMBER_ATTACK) : 0;
	/* Boss with a party: its fights, the path's and the boss's, played as a player would. */
	if (drv.item.kind == ITEM_BOSS && drvBosses[drv.item.args[0]].party.level != 0 && drvCountFight())
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? drvGetPlayerBattleButtons() : 0;
	if (path != NULL) {
		s32 cursor, answer = drvGetWindowAnswer(path, &cursor);
		if (drv.frames % BATTLE_PRESS_EVERY != 0) return 0;
		if (drv.item.kind == ITEM_EVENT && path->returns != 0 && drv.inFight && drv.fights > path->fights)
			return drvGetBattleMenuButtons(CMD_FIGHT, CMD_DEFEND, CMD_DEFEND);
		/* Name entry: circle types a letter, START moves the cursor to the end button, circle takes the name. */
		if (drvGetTaskWork(ADDR_namProc) != NULL)
			return (drv.frames / BATTLE_PRESS_EVERY) % 2 != 0 ? PAD_START : PAD_CIRCLE;
		if (answer < 0 || answer == cursor) return PAD_CIRCLE;
		return answer > cursor ? PAD_DOWN : PAD_UP;
	}
	if (drv.phase == PHASE_ENTERED && drvIsFieldItem(drv.item.kind) && drvIsEventRunning())
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? PAD_CIRCLE : 0;
	/* Boss: once the event and the fights are over the field is back, where circle would open the field menu. */
	if (drv.item.kind == ITEM_BOSS && drv.fight && !drvIsEventRunning() && !drv.inFight)
		return 0;
	/* Auto battle: picks AUTO on the start menu (cadence counted from the battle start, not the absolute frame), then
	   presses nothing. */
	if (drv.item.kind == ITEM_BATTLE && drv.item.autoFight) {
		gameTask_t *main = BATTLE_MAIN_TASK;
		if (drv.phase < PHASE_RUN || (drv.frames - drv.phaseStart) % BATTLE_PRESS_EVERY != 0 || !drvIsGameAddress(main) ||
		    main->work == NULL || *(s16 *)(main->work + BTL_STATE) != BTL_STATE_COMMAND)
			return 0;
		return drvGetBattleMenuButtons(CMD_AUTO, CMD_DEFEND, CMD_DEFEND);
	}
	/* Battleitem: the hero's ITEM in the first round, then every member plays as for a boss with a party. */
	if (drv.item.kind == ITEM_BATTLE_ITEM && drv.phase >= PHASE_RUN)
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? drvGetPlayerBattleButtons() : 0;
	/* Command: the hero takes the row every round (escape is the start menu's), circle picks the first entry and target
	   of a list it opens. At the end request every member attacks (the hero with the sword) so the battle ends. */
	if (drv.item.kind == ITEM_CMD && drv.phase >= PHASE_RUN) {
		s32 row = drv.item.args[0];
		if (drv.frames % BATTLE_PRESS_EVERY != 0) return 0;
		drvLogCmdRow();
		if (row == CMD_ROW_ESCAPE) return drvGetBattleMenuButtons(CMD_ESCAPE, CMD_SWORD, CMD_DEFEND);
		if (drv.fight) return drvGetBattleMenuButtons(CMD_FIGHT, CMD_SWORD, CMD_MEMBER_ATTACK);
		return drvGetBattleMenuButtons(CMD_FIGHT, (s16)row, CMD_DEFEND);
	}
	/* Boss: a window of the event after the fight takes row 0, then the next row each time it opens again (the hero's
	   room PC menu of event 16 loops back to itself until its last row). */
	if (drv.item.kind == ITEM_BOSS && drv.phase > PHASE_ENTERED) {
		s32 cursor;
		bool open = drvIsEventRunning() && drvIsWindowOpen(EVENT_WORK, &cursor);
		if (open && !drv.answerOpen)
			drv.answer = (char)('0' + drvGetRepeatRow(EVENT_WORK));
		drv.answerOpen = open;
		if (open && drv.answer - '0' != cursor)
			return drv.frames % BATTLE_PRESS_EVERY == 0 ? (drv.answer - '0' > cursor ? PAD_DOWN : PAD_UP) : 0;
	}
	if ((drv.item.kind == ITEM_BATTLE || drv.item.kind == ITEM_BOSS) && drv.fight)
		return drv.frames % BATTLE_PRESS_EVERY == 0 ? PAD_CIRCLE : 0;
	if (drv.pressEvery != 0 && drv.pressButtons == PAD_CIRCLE) {
		bool naming = drvGetTaskWork(ADDR_namProc) != NULL;
		if (naming && !drv.naming) {
			drv.namingStart = drv.frames;
			drv.namesEntered++;
		}
		drv.naming = naming;
		if (naming)
			return drvGetNameButtons();
	}
	/* Before an event starts the field is idle, where a circle opens the camp and the event waits on it. */
	if ((drv.item.kind == ITEM_EVENT || drv.item.kind == ITEM_BOSS) && drv.phase <= PHASE_ENTERED && !drvIsEventRunning())
		return 0;
	if (drv.pressEvery != 0 && drv.frames % drv.pressEvery == 0)
		return drv.pressButtons;
	return 0;
}

static u32 drvHash(const u8 *data, u32 size) {
	u32 hash = 2166136261u;
	while (size-- != 0)
		hash = (hash ^ *data++) * 16777619u;
	return hash;
}

/* Logs `- state ...` (no frame fields, so two runs compare line by line): the player, boot state, field mode, party
   size, the hero's HP and MP, money and hashes of the items, event bits and party records. */
static void drvLogState(void) {
	drvPlayer_t player;
	u8 *hero = PARTY_RECORDS + JOIN_HERO * PARTY_RECORD_SIZE;
	char *p = drv.line;
	if (!drvGetPlayer(&player))
		player.scene = player.map = player.x = player.y = player.dir = player.steps = -1;
	p = drvAppendStr(p, "- state");
	p = drvAppendField(p, "scene", player.scene);
	p = drvAppendField(p, "map", player.map);
	p = drvAppendField(p, "x", player.x);
	p = drvAppendField(p, "y", player.y);
	p = drvAppendField(p, "dir", player.dir);
	p = drvAppendField(p, "steps", (s32)player.steps);
	p = drvAppendField(p, "boot", drvGetBootState());
	p = drvAppendField(p, "mode", drvGetFieldMode());
	p = drvAppendField(p, "party", gameCountParty());
	p = drvAppendField(p, "hp", *(s16 *)(hero + CHR_HP));
	p = drvAppendField(p, "mp", *(s16 *)(hero + CHR_MP));
	p = drvAppendField(p, "macca", PARTY_MACCA);
	p = drvAppendField(p, "mag", PARTY_MAG);
	p = drvAppendStr(p, " items=0x");
	p = drvAppendHex(p, drvHash(PARTY_RECORDS + PARTY_ITEMS, PARTY_ITEMS_SIZE));
	p = drvAppendStr(p, " flags=0x");
	p = drvAppendHex(p, drvHash(PARTY_RECORDS + PARTY_EVENT_BITS, PARTY_EVENT_BITS_SIZE));
	p = drvAppendStr(p, " chars=0x");
	p = drvAppendHex(p, drvHash(PARTY_RECORDS, PARTY_CHAR_RECORDS * PARTY_RECORD_SIZE));
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Logs `- name slot=S len=L text=HEX frame=F` in the first frame of a name entry: namWork_t's humanId, nameLen and the
   name buffer's bytes (u16 grid codes on the Japanese disc, ASCII bytes on the English one). */
static void drvLogNameEntry(void) {
	static const char digits[] = "0123456789abcdef";
	const u8 *work = drvGetTaskWork(ADDR_namProc);
	bool shown = drv.nameShown;
	drv.nameShown = work != NULL;
	if (work == NULL || shown)
		return;
	char *p = drvAppendStr(drv.line, "- name");
	p = drvAppendField(p, "slot", *(const s16 *)(work + NAM_HUMAN_ID));
	p = drvAppendField(p, "len", *(const s16 *)(work + NAM_NAME_LEN));
	p = drvAppendStr(p, " text=");
	for (u32 i = 0; i < NAM_NAME_SIZE; i++) {
		*p++ = digits[work[NAM_NAME + i] >> 4];
		*p++ = digits[work[NAM_NAME + i] & 15];
	}
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Logs `- scene KIND map=M x=X y=Y dir=D frame=F vsync=V` when the loaded scene or its map changes. */
static void drvLogSceneChange(void) {
	s32 scene = SCENE_STATE[SCENE_CURRENT];
	s32 map = SCENE_LOCATION->map;
	char *p = drv.line;
	if (scene == drv.lastScene && map == drv.lastMap)
		return;
	drv.lastScene = scene;
	drv.lastMap = map;
	p = drvAppendStr(p, "- scene ");
	p = drvAppendInt(p, scene);
	p = drvAppendField(p, "map", map);
	p = drvAppendField(p, "x", SCENE_LOCATION->x);
	p = drvAppendField(p, "y", SCENE_LOCATION->y);
	p = drvAppendField(p, "dir", SCENE_LOCATION->dir);
	p = drvAppendField(p, "frame", (s32)drv.frames);
	p = drvAppendField(p, "vsync", gameVSync(-1));
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Retry: logs `- fight hp=H mp=M enemy=ID... frame=F` (the hero's HP and MP, the enemies' demons) when a battle
   reaches command input, and `- retry N retry|giveup frame=F` when the Retry / Give up window closes. */
static void drvLogRetry(void) {
	bool open = drvGetRetryPrompt() != NULL;
	gameTask_t *main = drvGetBattleMain();
	char *p = drv.line;
	s32 i;
	if (main == NULL && drv.overlay == OVERLAY_BATTLE && BATTLE_ENCOUNT_STATE == BATTLE_ENCOUNT_RUN)
		main = BATTLE_MAIN_TASK;
	if (drv.retryOpen && !open) {
		p = drvAppendStr(p, "- retry ");
		p = drvAppendInt(p, drv.retryCount);
		p = drvAppendStr(p, drv.retryCount < drv.retryLimit ? " retry" : " giveup");
		drv.retryCount++;
	} else if (!drvIsGameAddress(main) || main->work == NULL) {
		drv.fightLogged = false;
	} else if (!drv.fightLogged && *(s16 *)(main->work + BTL_STATE) >= BTL_STATE_COMMAND) {
		u8 *hero = PARTY_RECORDS + JOIN_HERO * PARTY_RECORD_SIZE;
		p = drvAppendStr(p, "- fight");
		p = drvAppendField(p, "hp", *(s16 *)(hero + CHR_HP));
		p = drvAppendField(p, "mp", *(s16 *)(hero + CHR_MP));
		for (i = 0; i < ENEMY_RECORDS; i++) {
			u8 *enemy = PARTY_RECORDS + (ENEMY_RECORD_FIRST + i) * PARTY_RECORD_SIZE;
			if (*(s16 *)(enemy + CHR_HP) > 0)
				p = drvAppendField(p, "enemy", *(u16 *)(enemy + CHR_DEMON));
		}
		drv.fightLogged = true;
	}
	drv.retryOpen = open;
	if (p == drv.line)
		return;
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	drvLogWrite(drv.line);
}

/* Replaces GameLoop's VSync(2): counts the frame and runs the script. Unpaced, the frame does not wait. */
s32 driver_vblank(s32 mode) {
	if (!drv.started)
		drvStart();
	drv.frames++;
	if (!drv.finished) {
		drvLogSceneChange();
		drvLogNameEntry();
	}
	drvPostState();
	if (!drv.finished && drv.retryLimit >= 0)
		drvLogRetry();
	drvStep();
	return drv.paced ? gameVSync(mode) : 0;
}

/* Replaces GameLoop's pad update call: writes the scripted buttons into port 1 of the BIOS pad buffer with
   interrupts off (the vblank handler rewrites it), then runs the game's update on them. */
void driver_pad_update(void) {
	u32 sr;
	if (!drv.started)
		drvStart();
	sr = drvDisableIrq();
	if (!drv.finished) {
		drvLogStateResults();
		drvLogAutosave();
		drvLogQuit();
	}
	if (!drv.finished) {
		u32 buttons = ~drvGetPadButtons();
		PAD_BUFFER[0] = 0;
		PAD_BUFFER[1] = PAD_TYPE_DIGITAL;
		PAD_BUFFER[2] = (u8)buttons;
		PAD_BUFFER[3] = (u8)(buttons >> 8);
	}
	gameUpdatePad();
	drvRestoreIrq(sr);
}

void driver_rumble(const char *event, s32 level, s32 low, s32 high, s32 milliseconds) {
	char line[LINE_MAX];
	char *p = drvAppendStr(line, "- rumble ");
	p = drvAppendStr(p, event);
	p = drvAppendField(p, "level", level);
	p = drvAppendField(p, "low", low);
	p = drvAppendField(p, "high", high);
	p = drvAppendField(p, "ms", milliseconds);
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	if (drv.started)
		drvLogWrite(line);
}

void driver_damage(s32 chr, s32 value, s32 from) {
	char line[LINE_MAX];
	char *p = drvAppendStr(line, "- damage");
	p = drvAppendField(p, "chr", chr);
	p = drvAppendField(p, "value", value);
	p = drvAppendField(p, "from", from);
	p = drvAppendField(p, "frame", (s32)drv.frames);
	*p++ = '\n';
	*p = '\0';
	if (drv.started)
		drvLogWrite(line);
}

/* Replaces OnOverlayLoaded's SetOverlaySlot(id, slot) call: records the load, logs it, then calls it. */
s32 driver_overlay_loaded(s32 id, s32 slot) {
	char *p = drv.line;
	if (id >= 0 && id < OVERLAY_COUNT)
		drv.ovlLoaded |= 1u << id;
	drv.overlay = id;
	p = drvAppendStr(p, "- ovl ");
	p = drvAppendInt(p, id);
	p = drvAppendField(p, "slot", slot);
	p = drvAppendField(p, "frame", (s32)drv.frames);
	p = drvAppendField(p, "vsync", gameVSync(-1));
	*p++ = '\n';
	*p = '\0';
	if (drv.started)
		drvLogWrite(drv.line);
	return gameSetOverlaySlot(id, slot);
}

/* Replaces evtCmdIfRand's D1RandGet call: an item with a path forces the rolls it takes (the jump needs a0 >= roll). */
s32 driver_event_rand(void) {
	const drvPath_t *path = drvGetSetupPath();
	if (path != NULL) {
		const char *rolls = path->rolls;
		if (drv.rolls < (s32)drvStrLen(rolls))
			return rolls[drv.rolls++] == 'j' ? ROLL_JUMP : ROLL_FALL;
		drv.rolls++;
	}
	return gameRand();
}

/* The work's next rand() returns VALUE in its low byte: the seed before the step that yields VALUE << 16. */
static void drvSetNextRand(u32 value) {
	RAND_SEED = ((value << 16) - RAND_ADD) * RAND_MUL_INVERSE;
}

/* First argument of the command at the work's pc, as evtReadArgs reads it. */
static s32 drvGetCmdArg0(const u8 *work) {
	const u8 *cmd = *(u8 *const *)(work + EVENT_CODE) + *(const u16 *)(work + EVENT_PC);
	u32 kind = (cmd[2] | cmd[3] << 8) & 0xF;
	switch (kind) {
	case ARG_KIND_S16: return (s16)(cmd[4] | cmd[5] << 8);
	case ARG_KIND_U32: return (s32)(cmd[4] | cmd[5] << 8 | cmd[6] << 16 | (u32)cmd[7] << 24);
	case ARG_KIND_ONE: return 1;
	case ARG_KIND_ZERO: return 0;
	default: return ((const s32 *)(work + EVENT_REGS))[kind];
	}
}

/* Raises the hero's stat STAT to the talker's: base stat plus the difference, then D1ChrParSet. */
static void drvRaiseHeroStat(s32 stat) {
	s8 *stats = (s8 *)(PARTY_RECORDS + JOIN_HERO * PARTY_RECORD_SIZE + CHR_BASE_STATS);
	s32 need = gameGetCharParam(gameGetTalkChr(), stat) - gameGetCharParam(JOIN_HERO, stat);
	if (need <= 0) return;
	stats[stat] = (s8)(stats[stat] + need > CHR_STAT_LIMIT ? CHR_STAT_LIMIT : stats[stat] + need);
	gameSetCharParams(JOIN_HERO);
}

/* Branch talk item, up to its last answered window: each talk check falls through, as the windows the sweep found
   follow the falls from the procedure's start. Sets what the check reads: the roll (the rand seed), the hero's level
   or stat, the event bit. A check on the talker's race or kind stays as it is. */
static void drvSetupTalkCheck(const u8 *work) {
	u32 op = *(*(u8 *const *)(work + EVENT_CODE) + *(const u16 *)(work + EVENT_PC));
	s32 level, need, bit;
	switch (op) {
	case TALK_OP_RAND:
		drvSetNextRand(ROLL_FALL);
		break;
	case TALK_OP_INT:
	case TALK_OP_MAGIC:
		drvSetNextRand(0);
		drvRaiseHeroStat(op == TALK_OP_INT ? CHR_STAT_INT : CHR_STAT_MAGIC);
		break;
	case TALK_OP_LUCK:
		drvSetNextRand(0);
		break;
	case TALK_OP_LEVEL:
		level = (s16)gameGetLevel(gameGetTalkChr());
		need = drvGetCmdArg0(work) == TALK_LEVEL_TWICE ? 2 * level + 4 : level;
		if ((s16)gameGetLevel(JOIN_HERO) < need)
			drvSetHeroLevel(need > LEVEL_MAX ? LEVEL_MAX : need);
		break;
	case TALK_OP_IFFLAG:
		bit = drvGetCmdArg0(work);
		if (gameIsEventBitSet((u32)bit))
			gameClearEventBit((u32)bit);
		break;
	}
}

/* Replaces evtRunScript's evtExecCmd call: the script runs several commands a frame, so a procedure the event passes
   through within one (a branch) is seen here. */
s32 driver_event_cmd(u8 *work) {
	if (drv.caller != NULL && drv.reached < 0 && work == EVENT_WORK && drvIsEventInCaller())
		drv.procEntered = true;
	if (drv.talkWork != NULL && work == drv.talkWork) {
		drv.procEntered = true;
		if (drv.answers[0] != '\0' && drv.answered < (s32)drvStrLen(drv.answers))
			drvSetupTalkCheck(work);
	}
	return gameExecEventCmd(work);
}

/* Replaces BtTalkRun's evtStartScript(work, 40, 0, 999, 0): the talk item starts its procedure with the talk code
   and type a talk from 40:0 that reaches it has. */
void driver_talk_start(u8 *work, s32 file, s32 proc, s32 mode, s32 hud) {
	if (drv.item.kind == ITEM_TALK && drv.phase == PHASE_ENTERED && drv.talkWork == NULL) {
		gameSetTalkCode((s16)drv.talk->code);
		gameSetTalkType((s16)drv.talk->type);
		file = drv.item.args[0];
		proc = drv.item.args[1];
		drv.talkWork = work;
	}
	gameStartScript(work, file, (s16)proc, mode, hud);
}

/* A GUN round needs an enemy the gun can hurt: from the game's roll, the first entry of the battle's encounter row
   whose demon does not take the gun without effect (a Ghost). */
static s32 drvGetGunRoll(s32 roll) {
	gameTask_t *main = BATTLE_MAIN_TASK;
	const u8 *row;
	s32 i, entry, rate;
	if (!drvIsGameAddress(main) || main->work == NULL)
		return roll;
	row = ENCOUNT_ROWS + *(s32 *)(main->work + BTL_ENCOUNT_ROW) * ENCOUNT_ROW_ENTRIES;
	for (i = 0; i < ENCOUNT_ROW_ENTRIES; i++) {
		entry = (roll + i) % ENCOUNT_ROW_ENTRIES;
		rate = gameGetAtrRate(gameGetDemonAtrType(row[entry]), ATR_GUN);
		if (rate != ATR_RATE_NONE && rate < ATR_RATE_SPECIAL)
			return entry;
	}
	return roll;
}

/* Replaces D1EncEnmGet's D1RandGet call: the talk item's encounter gets the demon at its row entry, the GUN row of
   the cmd item one its gun hurts. */
s32 driver_encount_rand(void) {
	if (drv.item.kind == ITEM_TALK && drv.phase == PHASE_ENTERED && drv.talkWork == NULL)
		return drv.talk->roll;
	if (drv.item.kind == ITEM_CMD && drv.item.args[0] == CMD_ROW_GUN)
		return drvGetGunRoll(gameRand() % ENCOUNT_ROW_ENTRIES);
	return gameRand();
}

/* Replaces dngCheckEncount's D1EncRollChk(level, attr) call: expert mode rolls an encounter per step, which a low
   zone level almost never passes, so the talk item's walk to the encounter passes it as the normal mode's full
   encounter count does. */
s32 driver_encount_roll(s32 level, s32 attr) {
	if (drv.item.kind == ITEM_TALK && drv.phase == PHASE_ENTERED && drv.talkWork == NULL && level > 0)
		return 1;
	return gameCheckEncountRoll(level, attr);
}

/* Replaces BtAtkEemyAct's D1DevActGet(demon) call: the enemyact item's action, else the game's roll. Port only. */
s32 driver_enemy_act(s32 demon) {
	return drv.enemyAct >= 0 ? drv.enemyAct : gameGetDemonAct(demon);
}

/* Movie playback blocks the task runner, so inject START at its own pad reads. */
u32 driver_movie_pads(void) {
	if (drv.stateRequest != 0 && drv.stateWhen == STATE_AT_MOVIE) {
		drvRequestState(drv.stateRequest);
		drv.stateRequest = 0;
	}
	return drv.movieSkip ? MOVIE_PAD_START : gameReadMoviePads();
}

/* Replaces lvupAllocProc's down test: moves the cursor off a stat at its cap, so circle presses place every point. */
s32 driver_lvup_down(s32 port, s32 bit) {
	u8 *work = drv.started && !drv.finished ? drvGetTaskWork(ADDR_lvupProc) : NULL;
	if (work != NULL && *((u8 **)(work + LVUP_STATS))[*(s16 *)(work + LVUP_CURSOR)] >= LVUP_STAT_MAX)
		return 1;
	return gamePadTestRepeat(port, bit);
}
