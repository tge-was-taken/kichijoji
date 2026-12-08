# Sweeps

A sweep is a set of driver items, one per game id (every event procedure, warp, boss or battle talk), run on Redux
and on the port and compared. Ids: `sweep ids KIND CATALOG_DIR`; templates: scripts/sweeps/KIND.txt.

    driver sweep KIND... [--both]         # every id of a kind in 12 lanes into data/runtime/sweeps/KIND(.tsv)
    driver template redux OUTDIR LANES TEMPLATE ID...  # chosen ids, Redux
    driver template port OUTDIR LANES TEMPLATE ID...   # the same ids on the release port
    driver compare REDUX.tsv PORT.tsv [IDS]        # ids that run on both, fail on both, fail on one

Redux results are stored under ~/.local/state/smt-decomp-work/sweep-store/ by sha256 of the driver ELF and of the
id's input.txt; a rerun with the same driver and input copies result.txt and `complete` and does not boot.
`--sweep-store=off` disables it.

## Items
- `event FILE INDEX`: evtStart(FILE, INDEX, 0): event INDEX of event file FILE (DATA.BIN entry FILE + 48).
  Reaches the location first (a new game from the title, then the field request if the scene or map differs),
  then waits until no event runs. The location is catalog_tables.h drvEventLocations where known (the map event that starts
  the procedure, else that of a procedure leading into it, `sweep entries`), else the script's. A party with no
  member gets the hero, as in play. Commands that use an overlay call into it without loading it (battles 55, 56 and
  73 overlay 0; shop and heal 59, 6C overlay 4; pictures and typed text 7C-8B overlay 7; some code_t handlers of
  5E overlays 2 and 6): the event that leads to the procedure loaded it with op 74. So the item first loads the
  overlay the procedure needs, with op 74 itself (evtCmdLoadOverlay on the event work, which also loads the data
  files of overlays 4-6): catalog_tables.h drvEventOverlays (`sweep header`: the first such command on the procedure's
  paths, unless an op 74 comes first), else the battle overlay. Waits while the camp's task runs: its code and data are
  overlay 1's. Started when the event work runs (state 32).
  End request: evtStop, once the event's battle (BtUpdateTask) has ended. The event sweep (`driver sweep event`, ids
  from `driver ids event`) runs files 0-31 (the battle talk files 32-40 are the talk sweep's) (empty table entries,
  offset FFFF, are no ids). An event of a battle talk file with a drvTalks row is the `talk` item of that procedure.
  A procedure in scripts/sweeps/event_callers.tsv needs its caller's state (an enemy, its picture, picture slots, a
  battle it resumes): the item starts catalog_tables.h drvEventCallers' start instead (the nearest procedure a map event
  starts with a path to it, else the procedure itself when a map event starts it, else a referrer: a jump, branch,
  call (2F) or fall-through into it) and sets up the path
  as boss does (bits, answers, rolls, alignment, partners), plus what its checks need: the hero level of
  code_t_06lvhk, the enemy demons of code_t_08nakc created in the COMP stock (up to 3, the Seraphim of 13:45), a
  demon there for code_t_6bgaai, a free stock record for code_t_09nmax (the last record is freed if the stock is
  full), the item of op 4E added (DAItemNumCal). A row with a target pc (third column) solves the path to that command
  of the procedure, not to its start, and the frames until the event passes it do not count against the budget (the
  5:3 and 13:45 fusion animations of code_t 64 and 63). A
  path with battles, or a procedure that starts or resumes a battle itself (55), gets the boss party (partners who
  join get their starting equipment) and the hero at level 99, base stats 40. Up to the procedure it presses circle
  every 8 frames (fights are won), answers the windows, gives a name entry (namProc) a one-letter name (circle, START
  to the end button, circle), and in the battle after the path's won fights every member defends (FIGHT, then DEFEND,
  entry 4 of each member's menu): the round ends with both sides standing, BattleAttack hands it back to the event
  (BtUpdateReturn, ovlBtGetReturn 4) and evtCmdBattle goes on with the next command, the procedure. Result field
  reached = frames until the event pc entered it (-1 never, within 12000 frames), checked at every command
  (driver_event_cmd replaces evtRunScript's evtExecCmd call), since the script runs several a frame; the budget counts
  from there. A procedure with its own battle runs to its end: in its battle every member attacks (FIGHT, SWORD,
  entry 0), and the frames while the pc is in the procedure or the battle runs do not count against the budget (up
  to 40000 frames from the item start). The boss item keeps the new game's level 1 hero (but for the bosses with a
  party, below), so boss results stay comparable with the earlier boss runs; the raised hero is only for event items
  with a caller.
- `map2d PLACE`, `map3d PLACE X Y DIR`, `warp ID`: field items on the generated tables in catalog_tables.h
  (`sweep header`): PLACE is a places.tsv id, map2d enters the 2D map at the place's entrance,
  map3d at X Y DIR on the place's dungeon map; warp ID is a maps.tsv row (its destination). From the title: a new
  game first; then scnRequest with location entry 0 (walk-in arrival, as the game's warps use; entry 6, the event
  map change, leaves a black screen waiting for a step event). Started when the scene and map are up with no event
  and field mode none; while an arrival event runs the item presses circle. No end request (ok after the budget),
  early when the scene or map changes.
- `boss ID`: a bosses.tsv row. At the boss's trigger
  location (first map trigger with a known map), fills the party (Vishnu, Indra, Fudou Myouou and the hero), joins
  the partners and sets the hero alignment and the event bits its path needs (sweep paths: the cheapest path in
  the event script from the trigger procedure to the fight), then evtStart(file, trigger proc), in a dungeon through
  dngEventStartProc so the field sleeps until the event ends (the player first faces as if he had walked in, his back
  to an open square that is not a link or warp pad: the game moves him to the square behind him when the event ends). Up to the fight it presses circle every 8 frames,
  answers yes/no and choice windows as the path says and forces evtCmdIfRand rolls (hook driver_event_rand); the bits
  are set again after a scene load the event makes. Started when a battle reaches command input (state 7) against the
  boss demon (earlier fights of the path are fought through; past the budget the item waits while the event or a
  fight runs, up to 40000 frames). End request: circle every 8 frames through the fights and the event, none once
  the event has ended; a window after the fight takes row 0, then the next row each time it opens again (the hero's
  room PC menu after boss 28 loops until its last row). Done when no event runs and the field mode is neither event
  nor battle (the field menu counts: a press as the event ends can open it); the 3600-frame end wait counts from the
  last fight's end; early when the event is idle 30 frames before a fight or a fight is lost (game over).
  Bosses whose first fight a new game's hero loses (13, 23, 57, 58, 77, 78; `sweep header` BossParties) get the
  party a player brings instead: the hero at the highest enemy level of the boss's fights (path and boss fight), his
  level-up points placed as a fighter does (strength to 40, then agility, then vitality), the strongest shops.tsv
  item per slot that he may equip, and the three fusable demons with the highest level not above his. The result
  line logs it as `party=LEVEL:D1/D2/D3 equip=I0/../I6 hero=LEVEL`. The hero gets the COMP (event bit 2) and the next
  allies in the same order fill its stock while it has room. Per status that stops a member acting (BtCondChek), the
  party buys BOSS_CURE_COUNT of the cheapest shop item that cures it (Dis-Paralyze, Dis-Stone), and gets macca for
  those plus one summon of each stock demon (level x 32): `- party macca value=N`, `- party buy item=I count=C
  price=P`. In every fight the party plays the battle menus by pad: a member with ITEM cures a member with such a
  status, the hero summons a stock demon (COMP) when fewer demons can fight than the party brought and the party has
  room for one (DAPartySlotMaxGet; a dead demon leaves its slot), else each member takes the attack that ranks
  highest (`- battle choice round= chr= cmd= skill= group= [slot=]`). No fight is
  forced: a lost fight still ends the item early.
  Level up: lvupAllocProc gives circle's points to the stat under the cursor, which stops at 40; the hook on its
  down test (driver_lvup_down, which finds the screen's work as the task running lvupProc) moves the cursor off a
  capped stat, so every point is placed. The port reaches it through a call redirect (src/redirect.tsv).
- `talk FILE PROC`: battle talk procedure PROC of file FILE (32-40) in a random encounter, as a talk from 40:0
  reaches it. Only BtTalkRun runs these files, with mode 999 (the talk command table), the talk code and message
  bank of the demon. catalog_tables.h drvTalks gives the procedure's setup (`sweep talks`, drvTalkSetups): the talk code
  (the demon's, plus 0x50 as code_b_zoku adds for a hero below the demon's level) and type (code_b_saki's argument)
  of a talk that reaches it, the hero level, and a dungeon location whose encounter row holds a demon with that code
  at entry ROLL (a procedure no talk reaches gets the setup of another in its file). Reaches the location as
  battle does, joins the hero if the party is empty, sets his level, enables encounters and walks forward, turning
  right at a wall (dngCheckMove 1 returns 1; 2 and 3 are doors, which open); expert mode's per step roll
  (dngCheckEncount's D1EncRollChk, driver_encount_roll) passes on a zone with encounters; D1EncEnmGet's D1RandGet
  (driver_encount_rand) gives the row entry. In the battle it picks TALK (start menu entry 1) and presses circle
  every 8 frames through BattleTalk's steps; BtTalkRun's evtStartScript(work, 40, 0, 999, 0) (driver_talk_start)
  sets the talk code and type (D1BSubTalkCodeSet, D1BSubTalkTypeSet) and starts FILE PROC instead. Started then;
  reached = frames until a command of the talk script ran. The walk leaves a terminal sign it turned to (cross) and
  answers NO to a prompt it stepped into (stairs). Ends when the talk's outcome
  is reached: the battle back at command input (state 7) or over (ok); stuck at the budget. Result fields code (the talk code) and
  bstate.
- `camp TAB:ROW` (camp.txt): the field menu (circle, overlay 1) on warp 0 with the hero and three demons, the COMP
  stock filled, 9 of every item, money, the hero at level 50 and event bits 0-2 (bit 2 is the COMP, D1GSCPUseChk; 0
  and 1 its program rows). Tab TAB (COMP MAGIC ITEM EQUIP STATUS CHANGE), row ROW (0-7), then the list scrolled to
  its end and back, paged, chosen into and backed out of (`keys`).
- `sysmenu ROW` (sysmenu.txt): the system menu (START) row ROW (quit, restart, config), its prompt answered no, and the
  CONFIG pages scrolled.
- `menu FILE:PROC` (menu.txt): each event procedure with an op 59 (shop), 6C (healer), 6E (terminal) or 5E code_t
  30 (fusion) or 75 (party pick), run as the event item with the camp setup, while `queue` presses scroll and choose
  through the menu it opens.
- `branch FILE:PROC:ANSWERS` (branch.txt): per yes/no or choice window of a procedure, one id per outcome, run as the
  event item (talk files 32-40 as the talk item) after `answers ANSWERS`. Field files: the path solver's path from the
  procedure's start to the window gives the answers before it and what the checks on the way need (event bits, an
  item, partners, rolls; catalog_tables.h drvBranches), set up as for an event with a caller. Result ok when the
  procedure reached its last answered window (and then ended, or ran to the budget), `missed` when it ended before.
  Windows past the answers get yes, and no when the same window opens again (a talk that asks again after a yes).
  Missed in jp-orig: 11:24 (code_t 34 jump) and 12 talk procedures whose windows follow random (code_b_qqqq, luck)
  or flag checks of the talk command table the solver does not model.
- `rooms MAP` (rooms.txt): every reachable cell of dungeon map MAP walked and each wall faced from each arrival
  (drvWarps walk-in rows, else a trigger cell), with Vishnu, Indra and Fudou Myouou and the hero at level 99 with base stats 40 (as for a path with battles), encounters
  off. Events,
  signs and messages get circle every 8 frames, cross after 900 frames (a menu: the cathedral, a shop) and cross off
  the map (a terminal's transfer); battles (an event's too) AUTO, the hero's HP refilled on the map (damage floors), a name
  entry given a one-letter name. A move that leaves the map returns to the cell it left; a step event
  that sends the player back shuts that way from this side. Result fields cells, triggers/of (drvTriggers cells
  visited), arrivals, returns, events; `- rooms event FILE pc x y dir moving cells frame` per event (at most 200).

- `cmd ROW` (battle.txt, ids 0-5): a random encounter on map 8 with demons 0 1 2 and 9 of every item, the hero
  taking command row ROW every round, see `cmd` in README.md.
- `saveload 0` (saveload.txt): on the run's own card, which does not exist yet: LOAD GAME and CONTINUE at the title
  with no file (`- load no file`), a save that formats the card, a save over file 1, the system menu's LOAD of file 1
  (the `load 1` item on the field), its QUIT answered yes (the suspend save) with CONTINUE from the title, then LOAD
  GAME of file 1. The card is new per run (`--card` in the run directory), so no state carries over.
- `savescreen 0` (savescreen.txt): on the run's own card the save screens' prompts answered other than yes
  (`saveanswers`): a save that refuses the format, one that formats and leaves the list with square, one that leaves
  with cross, a save to file 1 answering no to continue (back to the title), a save over file 1 refused then taken; the
  system menu's QUIT refused, then taken (the suspend save), CONTINUE refused at the title, LOAD GAME left with cross
  and square, then file 1 refused at its confirm and taken; QUIT refused at the overwrite of the suspend file, then the
  system menu's LOAD left with cross and square, then file 1. Every item ends ok.
- `fusion ROW` (fusion.txt, ids 0-3): the cathedral (event 5:1) on warp 0 with Salamander, Undine and Sylph in the
  party (the sword fusions' demons), the COMP stock filled, 9 of every item (the swords), money and the hero at level
  99; top menu row ROW, one fusion through to its animation, then leave. See `fusion` in README.md.
- `shop FILE:PROC:MACCA:ITEM` (shop.txt, one or two ids per shop procedure of shops.tsv, healers aside): on warp 0
  the hero alone, with no macca, items or equipment, visits the shop (each row refused, nothing to sell). Then with
  MACCA, 99 of ITEM (the first row), partner 2 and a cursed sword the hero wears, a second visit buys one of each row
  and sells a use item, a worn helmet and its spare, both armors, both swords and the 99. The poor wallet (every row
  but the first and last) and the rich one (999990, the money cap stops the sale of the 99). See `shop` in README.md.
- `campitem ITEM` (campitem.txt, the 25 use items whose record's first byte has 0x40, the camp's list): with the camp
  sweep's party and bag, the camp's ITEM tab uses ITEM on a member in the state it needs, see README.md.
- `battleitem ITEM` (battleitem.txt, the 43 use items with 0x80, the battle's list): the cmd sweep's encounter, the
  hero using ITEM until it is used, then the battle fought to its end. A battle that ends before the hero's turn
  (the enemies flee or fall) leaves the item unused: the hero walks into the next encounter (up to 5), as a player
  would. Used means its count dropped during a battle; a win's drops (Magic Stone) can raise it again.
- `rag 0` (rag.txt): Rag's gem shop (event 3:16) on warp 0 with a full COMP holding 4 demons, 9 of each gem and 98 of
  the first gem's item; every trade of the `rag` item, so the first gem's second trade finds no room, spirit 0's
  second an ally already and the spirits after the stock fills (two trades) no room. See `rag` in README.md.

Event 11:126's soak crash (seed 409) is a driver context gap, not a game bug. It falls through to 11:130, whose
`code_t_26join` uses `D1StockSpaceSearch`'s -1 when the stock is full, writing 124 bytes before `pty_ptr` over
`msgBanks`. In play 11:123's `code_t_09nmax` sends a full stock to 11:125 before it can enter 11:126. The event item
starts its caller with a free stock record when its path crosses a stock room check (code_t 9), as 1:48's and 11:126 to
11:130's do. The other event demon joins include their check in the same procedure. The party and path state are set
once per item, not on each retry while the field waits to start the event.
