# In-game test driver (PS1 SMT1)

From the first game loop frame the driver runs a script of items and writes one result line per item to result.txt.
Scene items enter game states through the game's own functions (the title state machine, the scene request, the
event start, party join and random encounters); pad items press buttons for the menus and prompts inside those
states. Model: ~/projects/p2-decomp/.agent/runtime/driver.

The same C runs in two builds, so one script runs on both:
- PCSX-Redux: a MIPS object Redux loads beside the retail game (SLPS-03170). Built in redux/ (its Makefile, hooks.S,
  redux.c with the PCdrv files, the interrupt mask and the guest command ports, and the generated smt1_addrs.h of PS1
  addresses), with the run scripts and Lua probes.
- The native port: marked C inside game.o (CMake target game-driver). include/smt1_addrs.h gives the same ADDR_ names
  as host addresses of the IDB names, src/driver_file.c the files (script.txt is `--script=FILE`, result.txt is in the
  working directory), src/patch.c and src/movie.cpp call the hooks (hooks.h) at the sites Redux patches.

Files: driver.c (items), driver_io.c (text and parsing), game.h (the game state the driver touches, by ADDR_ name),
hooks.h, types.h; the build generates catalog_tables.h from the catalog (`sweep header`). scripts/ holds the
item scripts for both builds.

## Build and run
Redux (in redux/):

    make                       # build/driver_smt1.elf, build/driver_smt1.map; generates build/include/smt1_addrs.h
    tools/bin/driver run driver/scripts/title.txt RUN_DIR [-trace-png-every 60] [-trace-wall-seconds 900]
    tools/bin/driver scripts OUT_DIR SCRIPT...  # one boot per script, OUT_DIR/<script name>/, two at a time
    tools/bin/driver frame FRAME OUT         # Redux's VRAM after frame FRAME, as kichijoji --dump-frame
Needs PCSX-Redux from ~/src/pcsx-redux branch smt-trace (local only, docs/smt-trace.md), gcc-mipsel-linux-gnu,
.agents/tools/bin/ps1trace and tools/bin/driver and tools/bin/sweep (tools/driver.cs, tools/sweep.cs, published by tools/setup.cs). RUN_DIR is the
PCdrv root (script.txt in, result.txt out) and gets counts.tsv, tags.tsv, indirect.tsv, state-NN.sstate (first vblank after each tag), vram-NN.bin (VRAM at each tag), png/ and
redux.log.
Names: `ps1trace join NAMES EXE OVLDIR RUN/counts.tsv RUN/named.tsv` (see "Names" below).

Lanes (`driver template redux OUTDIR LANES TEMPLATE ID...`, 1-12): 200 event ids (sweeps/event.txt), nothing else running, peak
RSS summed over the processes, load is the peak 1-minute average. Results equal port69/redux_event.tsv and port_event.tsv.

| lanes | Redux wall | Redux RSS | load | port wall | port RSS | load |
| --- | --- | --- | --- | --- | --- | --- |
| 4 | 245 s | 1.1 GB | 6.3 | 55 s | 0.6 GB | 14.8 (still the previous run's) |
| 8 | 162 s | 2.2 GB | 12.2 | 37 s | 1.1 GB | 8.8 |
| 12 | 128 s | 3.1 GB | 17.1 | 36 s | 1.8 GB | 10.7 |

12 is the cap: the fastest, and well under 8 GB. Redux results are stored by driver ELF and input hash (sweeps.md).

Port: `kichijoji --headless --script=FILE [--dump-frame=N]` in the directory that gets result.txt.

## Script (one item per line, `#` lines are ignored)
Scene items enter a game state, run their budget, then end on request (see Result log). Their entry from the title
goes through the game's own new game (title menu result 2), so the game state is a fresh new game.
- `frames N`: budget of the following scene items, counted from the frame their state started (default 600).
- `title`: the title menu. While the title runs its attract text (title task states 4-0x34) the driver sets state
  0x35, the state START leads to. The opening FMV (OP01/OP02_A, about 4300 vblanks) still plays: the title starts
  it in the same call that leads to the menu. Started when the inner menu waits for a result. No end request: the
  menu is the base state the other items start from.
- `newgame [CHOICE]`: as title, then writes CHOICE into the title menu's result (2 new game, 3 expert; 0 and 1 are
  the memory card loads). The title then runs its own new game path: scnRequest(DREAM 1). Started when the
  DREAM 1 scene has loaded and the boot task dispatches scenes (boot=3). End request: bootReturnToTitle.
- `field KIND MAP X Y [DIR]`: scene KIND (0 2D map, 1 dungeon) at map MAP, X, Y, direction DIR (0-7 from north).
  At the title: a new game first. In game (boot=3): backs out of the camp with cross (it outlives the scene change),
  ends a running event (evtStop, after the event's battle has ended), then scnRequest(KIND, location) as the event
  map-change command (evtCmdMapChange, command 36) does.
  Started when that scene and map have loaded. End request: bootReturnToTitle. Also sets the location event and
  battle items use.
  Verified locations: `field 1 8 61 5 0` (dungeon corridor, the return point command 36 sets for 2D (22, 83)),
  `field 0 0 22 83 0` (2D map, Shinjuku).
- `location KIND MAP X Y [DIR]`: where the following event and battle items run (same arguments as field). The
  scene changes once no field talk runs (msgTalkRunStep 0); circle every 8 frames closes an open message (a chest's).
- `event FILE INDEX`, `map2d`, `map3d`, `warp`, `boss ID`, `talk FILE PROC`, `rooms MAP`: the sweep items, see
  [sweeps.md](sweeps.md).
- `saveanswers TEXT`: the next save screen answers its prompts by TEXT, one character per prompt (a yes/no window or the
  file list of a save or load): y or n the window's row, 1-4 the list's row, x cross, s square. The screen waits with no
  press while a prompt's message runs. `- save answer mode step msg answer frame` per prompt. Prompts past TEXT take the
  item's own presses. An item during which the screen closes with answers left ends missed.
- `answers TEXT`: the next event or talk item answers its yes/no and choice windows by TEXT ('y', 'n' or an option
  digit per window) and logs `- window N file= pc= answer= frame=` as each opens; result `missed` when its procedure
  ends before the last one. Used by the branch sweep.
- `fusion ROW`: the next event item's cathedral (code_t 30, uniProc) takes top menu row ROW (0 two demons, 1 three, 2
  leave, 3 sword), moves each pick list down to a row with a result (SEL_NO_RESULT clear; past a row whose result
  uniCheckResult refused) and takes it, answers yes, then leaves by row 2. `- fusion row state pick cursor count
  noresult mode picks result frame` when uniProc's or the pick list's state changes. Result `missed` when the
  cathedral ends without the fusion, stuck at the budget.
- `rag`: the next event item's Rag (op 6D, ragProc) trades each gem for its item, then the first gem again, then
  spirit 0 (demons 62-69, uKohoTbl's 3 gems), also trying a gem that fits none after its first and its second gem,
  spirit 0 again (an ally already), then spirits 1-7 until the stock is full, and leaves. Every gem fits a spirit, so
  a first gem that fits none (ragStepSpiritNoMatch1, Reselect1) never happens. Gems are picked in the two column gem
  list; cross backs out once a trade's picks are used up (no room, an ally already). `- rag mode step entry pick
  gems frame` when Rag's step changes. Result `missed` when Rag ends before the last trade, stuck at the budget.
- `shop [ITEM COUNT]...`: the next event item's shop (op 59, shopProc) buys one of each list row, each for the next
  member of the member list, sells COUNT of each ITEM (the holder list picks each unpicked holder, the quantity box
  stops at the money cap), then leaves. A SELL with nothing to sell counts as the sales. Yes on each yes/no, circle on
  a message only while its page waits for a button. `- shop mode step item qty count worn macca frame` when the
  shop's step changes. Result `missed` when the shop ends before its buys and sales, stuck at the budget.
- `movie skip|play`: skip makes movPlay's pad reads (movReadPads, 3 hooked calls) return START, so FMVs end at
  once; boot to a loaded field takes about 1000 vsyncs.
- `battle [DEMON...]`: a random encounter on the location field, won through the game's normal win path. Reaches
  the location as event does and waits until the field runs (no event, field mode none). Then fills the party: each
  DEMON (0-293, at most 5) is created in a free COMP stock record as a talk recruit does (D1StockSpaceSearch,
  D1CharBufCreateDevil) and summoned into party slots 0, 1, ... (D1CPDevSummon); the hero joins through the event
  join command (code_t_26join, argument 0) into the next free slot. Enables encounters (DAEventBitOff(0xFF),
  DAEncountSet(2550)) and holds up (turning right at a wall), so the dungeon step's CheckEncount starts a battle (expert
  mode rolls each step by the zone instead and may need several steps): field mode 1 loads
  overlay 0 and runs BtStartEncount (scnModeTable). Started when the battle main task reaches command input
  (state 7). End request: the party fights, circle every 8 frames (FIGHT, targets, the result and reward
  messages). Done when the field mode is back to none (result 1, fade-in and field redraw); a game over leaves
  boot state 3. A game over before command input (the enemy's turn first) starts a new game and enters again, as
  does `talk`.
- `autobattle [DEMON...]`: the same fight, but the party picks AUTO on the start menu (cursor moved every 8 frames from the
  battle start) and no button is pressed after it. Done when the hero's EXP changes (result `early`), else `ok` at the
  budget (the reward messages wait for a button at the game's standard message speed). Used by the battle-speed check.
- `cmd ROW [DEMON...]`: the same fight, the hero taking his menu's row ROW every round (0 SWORD, 1 GUN, 2 COMP, 3 ITEM,
  4 DEFEND) or ROW 5 the start menu's ESCAPE; the other members defend and circle takes a list's first entry and
  target. GUN steers the encounter roll (D1EncEnmGet) from the game's entry to the next demon of the row the gun
  hurts (a Ghost takes it without effect). `- battle cmd row cursor count frame` once the hero's menu opens. End
  request: every member attacks, the hero with the sword. Done as `battle`.
- `battleitem ITEM [DEMON...]`: the same fight. Until ITEM's count drops (a surprise round or PANIC can cost the hero
  his turn) the hero uses ITEM with his ITEM command on the slot of the member below (an enemy group's item on group 0)
  while the others defend; then every member plays as for a boss party until the battle ends. Before the walk the member
  takes the state the item is for: the first party demon (the hero for the incense) gets the status a Dis- item cures,
  DYING or DEAD for Embryonic Extract and Revival Incense, half HP and no MP for the heals (Soma also POISON); Magic
  Bottle empties the party's MP. A dead, dying or stone member then moves out of the front row as the game moves it
  (DAPartyUpdateOrder). `- use target item effect chr status count`. A battle that ends with the count unchanged
  (the enemies fled or fell first) is followed by the next encounter, up to 5 (`- battleitem retry battle result
  frame`). missed when the count never dropped during a battle (a win's Magic Stone drop can raise it again).
- `campitem ITEM`: on the idle field circle opens the camp; the top menu's cursor (campCmdMenu) moves to ITEM, then
  USE, the item's row of the list (`- campitem list item row`, -1 not listed), for a member item the target's row of
  the party list (`- campitem target`), and circle answers each message. Once the count drops (`- campitem used`)
  or the game closes the list (`- campitem refused`: no member can use it, none carried, not listed) cross leaves
  each menu and the camp. Target state as battleitem. Done when the camp has closed; missed when the count did not
  drop.
- `save [KIND]`: the save screen (savCreate KIND, default 1 save) on the location field, reached as event does, once
  the field is idle (no event, field mode none, pads enabled: a talk window still open crashes msgRunTalk); a field reached straight from a new game gets the hero first (DAChrExistCntGet 0), else the save writes an empty
  file. Circle every 8 frames (file 1, yes, the end message). ok once the screen has finished (savIsDone), stuck when
  it has not within the budget.
- `load [ROW|continue]`: at the title, DOWN to LOAD GAME (CONTINUE with `continue`, the suspend file), then circle
  every 8 frames through the continue screens (file 1) until the game runs. ROW (1-4, 4 the autosave's AUTO row)
  first moves the load list's cursor there with DOWN. With no file the title takes its own no-file branch
  (ttlScreenHasSave): the item logs `- load no file row=R` and ends ok. On the field in game (boot=3) it opens the
  system menu with START, picks LOAD, moves the load list to ROW and circles; ok once the loaded field is idle. Logs
  the `- state` line when the game runs. From the title: started when a scene is up in game (boot=3), end request
  bootReturnToTitle.
- `ingame`: waits until a scene is up in game (boot=3), as a `--load-autosave` boot gets there by itself, logs the
  `- state` line and ends ok.
- `savestate [AFTER|movie|card]`, `loadstate [AFTER|movie|card]`: the save or load state hotkey (`play.save_states`
  on, with a card file) AFTER frames from now (default 0), at the next movie frame, or once a card command waits for
  its sync; ends at once. At the next frame start the driver logs `- savestate taken` or `- loadstate loaded` with the
  `- state` line of the game as saved or loaded, `- state refused` when refused, and `- state written` once the file
  is written. Port only. Each autosave write (`play.autosave`) logs `- autosave written` and the `- state` line at the
  next frame start, and `- autosave indicator frames=N` when the AUTOSAVE indicator hides (port only).
- `options [BUTTONS...]`: the system menu's CONFIG screen on the running field: START every 8 frames, DOWN to the CONFIG
  row, circle; then each BUTTONS word (`down`, `r1`, `circle+right`) is one press per 8 frames. ok 16 frames after the
  last press, with `page=` (0 the game's CONFIG page, 1 and up the port's pages in table order), `row=` and `value=` of
  the cursor row. Redux has the CONFIG page only (L1 and R1 do nothing there).
- `close`, `altenter`: a window close and Alt+Enter as the port's window gets them; end at once. The first close asks
  in the game whether to quit (`- quit prompt frames=N` when it hides after NO), a close while it asks quits, YES ends
  the run. altenter switches windowed and borderless and writes `display.screen_mode`. Port only.
- `give ITEM COUNT`, `bit N`: add COUNT of item ITEM (DAItemNumCal), set event bit N (DAEventBitOn).
- `- state scene= map= x= y= dir= steps= party= hp= mp= macca= mag= items= flags= chars=`: the field and the hero,
  and FNV hashes of the carried items, the event bits and the character records; written by savestate and loadstate, so
  two runs compare line by line.
- `keys WORD...`: one press per 8 frames from the item start; WORD is BUTTONS (as press) or BUTTONS*N, N presses
  (`none*4` waits four press slots). ok 16 frames after the last press. Used by the camp and sysmenu sweeps.
- `queue WORD...`: presses as keys, made while the next scene item runs (from its run phase, before its own presses);
  several queue lines append. Used by the menu sweep to scroll and choose through the menu an event opens.
- `party [DEMON...]`: on a field with an empty party, the hero and the DEMONs join as the battle item's party.
- `join CHR`: partner CHR (1-3) joins the party in his starting equipment (D1ChrEquipInitTable).
- `equip CHR SLOT ITEM`: CHR wears ITEM in equipment slot SLOT (0-6, DAChrEquipSet); -1 empties the slot.
- `stock FIRST LAST`: demons FIRST-LAST created in the free COMP stock records (D1CharBufCreateDevil), until it is full.
- `bag COUNT`, `money MACCA MAG`, `level N`: COUNT of every item id (0-255, DAItemNumCal); the macca and magnetite;
  the hero at level N with one point per level spread over his stats and full HP.
- `wait N`: run N game frames.
- `walk BUTTONS MOVES`: on the running field (dungeon or 2D map), waits until the pad moves the player and no move
  runs (dngMainProc or FieldMapProc, no event, field mode none), then holds BUTTONS every frame until MOVES moves
  have ended and logs ok once the player is idle. A move is a change of square, of facing in a dungeon (dngWork pos),
  or a bump against a dungeon wall (its slide ends). Early when the scene or map changes, an event runs or a field
  mode starts (a step event, an encounter); timeout at the budget (a 2D map wall). Fields: frames (from the frame
  before the first held one), moves, scene, map, x, y (dungeon x and z, 2D the square), dir (dungeon 0-4095, 2D the
  pad direction 0-7), steps (the field's step counter: dungeon moonSteps, 2D stepCount), mode, ev (1 while an event
  runs), enc (the encounter count, DAEncountGet). Used by the movement-speed and difficulty checks.
- `patrol MOVES`: a dungeon walk (as walk, same result fields) that holds up and, after each bump against a wall,
  down for the turn around, so the player goes back and forth along a corridor. Used by the difficulty check.
- `encount N`: allow encounters (event bit 0xFF off) and set the encounter count to N (DAEncountSet, 0-2550). Used by
  the difficulty check's encounter walk.
- `press BUTTONS EVERY`: from now on, hold BUTTONS for one frame every EVERY frames (`press none 0` stops).
  Names: select start up right down left l2 r2 l1 r1 triangle circle cross square, combined with `+`.
  With `press circle N` a name entry gets right to the n-th letter for the n-th name (the game refuses a name
  already given), circle, START to the end button and circle, so a new game runs past its name entries.
- `hold BUTTONS N`: hold BUTTONS for N frames.
- `tag NAME`: start a trace session NAME (Redux; logged ok in the port, which has no trace). Scene items also send a tag named after the item when their state starts,
  so each item has an entry session (the previous tag) and a session of its own.
- `waitovl ID [MAX]`: wait until overlay ID (0-7) loads, at most MAX frames (default 3000).
- `pace on|off`: on keeps the game's VSync(2) wait (30 fps), off skips it. Use on: unpaced, the screen stays black
  after the first boot movie (seen to vblank 5657), so the title never comes.
- `soak SEED FRAMES`: plays for FRAMES frames without a fixed script. Each time the written items have run it picks
  the next few for the state the game is in, from its own xorshift generator seeded with SEED (never the game's), so a
  headless run of one seed replays exactly. Title menu: a start point (`warp`, `map2d`, `event` or `boss` from the
  catalog, the menu rows by hand with `press circle`, or `loadstate`); other title states press START. The quit prompt
  (QUIT GAME) gets triangle, so the run goes on. Field with
  nothing open (the camp counts as a menu, and the items back out of it first): walks, patrols, `encount`, opening
  the system menu, single presses, `save` and `options` (after a `location` of the field, so they stay there),
  `setting`, `savestate`, `loadstate`, `return`, a catalog `event`, the
  antique shop (`event 12 1`), `warp`, `altenter`, `wait`; a field with no party gets the hero and
  0-3 random demons a player can recruit or fuse (0-246, with the Apostates fusions give; the rows after are enemy
  humans, machines and bosses, which break drawing in a party) through `battle`. Battle,
  event and menus: presses weighted toward circle (menus also cross). After 9000
  frames without the field or the title menu (a menu loop) it warps out, unless a battle runs (the warp would wait for
  an event's battle to end). The script goes on after the soak.
  `tools/bin/driver soak OUTDIR LANES FRAMES SEED...` runs seeds in lanes and groups the failures (`driver crashes`).
- `replay FILE`: runs the item lines of FILE with the soak left on, as the run that recorded them had it: the soak's
  pad answers (the quit prompt) still apply, and nothing is picked. SoakPick (smt-soak/derive) writes FILE from a
  run's result.txt and a script whose soak line becomes this item, so the run repeats its own inputs. The script goes
  on after the lines, which is where the run ended; a crash in the lines leaves the item without a status line.
- `return`: back to the title as the system menu's end game does (bootReturnToTitle), once the field runs with the pads
  enabled (a game over's own return disables them); `bad` outside the game, `timeout` after 600 frames.
- `exit`: end the run (also after the last line).
- `retry N`: answer the port's Retry / Give up window (`play.retry_battle` on) Retry for the first N windows, then
  Give up (cursor moved and circle pressed every 8 frames). Turns on the `- fight` and `- retry` lines. Port only:
  Redux has no window. Used by the retry-battle check.
- `align N`: set the hero's alignment (DAChrAlignSet). Used by the rumble event check (the Cathedral B8 event tests it).
- `enemyact N`: force the enemy action roll of BtAtkEemyAct (D1DevActGet): 0 attack, 1-3 skill, -1 the game's own roll.
  Port only. Used by the rumble critical check (`enemyact 2` makes boss 11 use Critical every round).

## Result log (result.txt)
`INDEX KIND ARGS STATUS [frames=N entered=E boot=B scene=S map=M x=X y=Y dir=D ev=V ...] frame=F vsync=V`.
A scene item first writes a `start` line. STATUS: ok (ran the budget, then ended on request: newgame and field
are back at the title (boot=2), the event is idle, the battle is back on the field; title has no request; save: the
screen finished), early (the state ended by itself: title left its menu, new game left boot state 3, the field scene
or map changed, the event ended, the battle mode ended), stuck (the state did not start within budget + 3000 frames, or did not end 1800 frames
after the request). A `start` with no result after it is a crash or a wall timeout (see redux.log and its `exit N`
line). Fields: frames since the item start, entered = frames until its state started, boot state, current scene
kind and location, event work state (128 idle); title adds skipped=1 if the attract text was skipped, battle adds
mode (field mode), bstate (battle main task state), bresult (BtResult), fresult (BtFieldResult), exp (the hero's EXP), macca and mag.
Other lines: `- ovl ID slot=S` per overlay load, `- scene KIND map= x= y= dir=` when the loaded scene or map
changes (255 while none), `- name slot=S len=L text=HEX frame=F` in the first frame of a name entry
(namWork_t's humanId, nameLen and the 18 bytes of the name buffer), `done` after the last item. After a `retry` item: `- fight hp=H mp=M enemy=ID...` when a
battle reaches command input (the hero's HP and MP, the demon of each enemy record 16-23 with HP above 0) and
`- retry N retry|giveup` when the window closes. The port also logs `- rumble EVENT level= low= high= ms= frame=F` for each
pad rumble request when `input.rumble` is on (nothing when off; Redux has no pad rumble), and
`- damage chr=C value=V from=A frame=F` for each HP damage of a battle hit (BtAtkDamageApply, any side), a chest trap or a
damage floor (party records 0-15, enemies 16-23; A the attacker, -1 for a trap or floor).

## Design
- Address 0x80200000 (redux/src/driver.ld), past the retail 2 MB; Redux runs with -8mb. The game heap ends at
  0x80200000 - 0x8000 (InitGame), so nothing of the game reaches it.
- Hooks (redux/src/hooks.S .patch, {address, retail word, new word}; Redux applies them when the CPU reaches .patch_pc,
  the EXE entry, and refuses a mismatch): GameLoop's pad update jal (800141BC) -> driver_pad_update, which writes
  the scripted buttons into the BIOS pad buffer (padBuffer) with interrupts off and calls padUpdate;
  GameLoop's VSync(2) jal (800141E4) -> driver_vblank (frame count, scene log, script); OnOverlayLoaded's
  SetOverlaySlot jal (80019F34) -> driver_overlay_loaded; lvupAllocProc's down test jal (80043C90) ->
  driver_lvup_down; evtRunScript's evtExecCmd jal (80052F1C) -> driver_event_cmd; BtTalkRun's evtStartScript jal
  (80056970) -> driver_talk_start; D1EncEnmGet's D1RandGet jal (8004AEBC) -> driver_encount_rand. The port calls the same
  functions in place of those calls (GameLoop, OnOverlayLoaded and evtCmdIfRand in src/patch.c, movPlay's
  movReadPads in src/movie.cpp, lvupAllocProc's down test, evtRunScript's command call, BtTalkRun's script start and
  D1EncEnmGet's roll through lvupTestDown, evtExecDriverCmd, evtStartDriverTalk and D1EncGetDriverRand in
  src/patch.c, src/redirect.tsv) when --script is given.
- A task word the driver follows is checked with drvIsGameAddress (Redux: main RAM; the port: the game data
  section): while the battle mode starts, the scene work's task word holds a small number, which the port cannot read.
- driver_vblank runs after the task runner in each GameLoop frame, so its game calls run where a task's would.
  Blocking FMV playback runs inside a task and does not reach GameLoop: those vblanks pass without driver frames.
- Game structure used (combined.i64, read only): the boot task (bootTask, bootUpdate) loads overlay 7
  (title, ttlUpdateTask), waits for the title task, then each frame runs the event work (evtWork,
  evtUpdateWork) and scnDispatch. scnRequest(kind, location) stores the location (scnLocation) and the
  requested kind (scnState byte 2); scnDispatch creates the scene task (scnTask): kind 0 2D map
  (scnStartMap2D), 1 dungeon (scnStartDungeon), 2-4 dreams (scnStartDream). Callers: the title, event
  commands 36 (evtCmdMapChange) and 47 (dream), map exits. There is no debug menu (no debug
  flag, the pad update reads port 2 but only event command sub_80054580 tests it, with a script-given port); the
  leftovers are the uncalled debug battle task BtDbgCreate, the unreferenced m2dDebugWarp and FntPrint state names.
- Field modes: the field scene task (scnUpdateDungeon, scnUpdateMap2D) starts one mode at a time from scnModeTable
  (16-byte entries: file, init, update, pause and fade flags; mode in scene work byte 16, 0xFF none): 0 event
  wait, 1 battle, 2-3 menus (overlay 1), 4 system menu. A dungeon step with a battle request (CheckEncount,
  dngRequestBattle, dngTakeBattleRequest) starts mode 1: overlay 0 loads, its entry BtStartEncount creates the
  encounter task (BtCreateDungeonEncount or BtCreateMapEncount; formation from the map's encounter table), which
  creates the battle main task. scnUpdateModeBattle polls BtFieldResult: 1 ends the mode (scnEndMode,
  scnResumeField, fade-in, field redraw), 2 game over. The user's debug battle cheat writes BtDbgCreate over the
  mode 1 entry; on a win nothing then sets BtFieldResult (writers: the encounter tasks, BtUpdateTask, BattleAttack
  in one path), so the field keeps polling (softlock, by code reading).
- Leaving the game: bootReturnToTitle (game over through bootStartGameOver, the menu's end game) creates
  bootUpdateReturnToTitle: fade out, scnEnd and evtStop, bootFreeGame, then bootLoadTitle(1) (boot state 1,
  overlay 7 again). Leaving a battle: BattleAttack sets main state 13 (BattleEndCheck) with BtResult 3 (no enemy
  left) or 2 (party lost); BattleEndCheck runs the result and reward messages; the encounter task then copies
  BtResult to BtFieldResult and frees itself.
- redux/build/include/smt1_addrs.h is generated by `ps1trace addrs` from smt1_names.tsv and syms_smt1.txt (alias, name[+off]
  or =constant). Aliases are the IDB names; an overlay name gives its runtime address in the overlay window.
- game.h types the game state the driver touches (task, location, scene kinds, work offsets).
- Toolchain: mipsel-linux-gnu-gcc 14, -march=r3000 -mabi=32 -G0 -msoft-float -mno-abicalls -fno-pic.

## Names
`.agents/tools/ida/ps1/name_runtime.py` names (live over MCP, idempotent, then idb_save) every function and global
the driver uses or reads. `.agents/tools/ida/ps1/export_runtime_names.py` (run in combined.i64 with OUT set) writes smt1_names.tsv;
`ps1trace funcs smt1_names.tsv smt1_funcs.txt` writes the -trace-funcs list. `ps1trace join` maps each counts.tsv
row (address, hash of 32 code bytes) to the EXE or the overlay whose bytes match and adds the IDB name.
EXE rows whose 32 bytes include a hook word show segment TEXT* (GameLoop, OnOverlayLoaded).
`ps1trace phases RUN/named.tsv PREFIX` splits a joined run by tag into PREFIX_<tag>.tsv (addr, name, segment, count).
