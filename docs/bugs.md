# Original game bugs

Status: the registry, `FIX_BUG` and the two switches are in. Reads of kernel RAM and of stack words outside the frame
have no PS1 value in the port, so their fixes always apply (category breaking: hudPanelModeNone, hudDreamPanelLayout,
hudPanelModeRange, msgCloseTalkNoTask, enmPicShakeNoTask, winMenuItemsNull, shopAntiquePriceNull, shopSellPriceNull, msgBoxTextNull,
ragInfoTitleNull);
shopSellListLong always applies too: its stale pointer writes would corrupt the heap.
evtTypeDrawModeUnreserved and msgScrollPastEnd have a switch.
Generic for ports built like this one.

## Direction
asm2c's translations stand in for C until decompiled, matching C replaces them function by function (as p2-decomp's
matching decompilation does): the same source builds byte-identical PS1 code in the matching build and native code in
the port. Each replacement is checked by the replay vectors and the phase comparisons, like a translation is today.

## Two behaviours per bug
Every known bug of the original game has an entry in one registry, `bugs.tsv`: id, function(s), class, category (below), the
original behaviour, the fixed behaviour, how the original value is reproduced, effect on play, and the description shown in the
settings menu.

Classes:
- memory: reads or writes outside an object (the out-of-bounds scan's sites: HUD table past its end, stack slots of
  earlier calls, null message tasks). Original: the PS1 value, reproduced by measurement. Fixed: the intended read
  (bounds check, the right index, a null test).
- logic: wrong results inside the rules (a formula, a flag test, an off-by-one in a loop). Original: as shipped.
  Fixed: as intended, argued from the code and documented.
- presentation: wrong graphics, text or sound with no effect on play. Fixed: corrected output.

## In code
- One macro, `FIX_BUG(id)`, in one header (`include/bug.h`). In the matching build it is the constant 0, so the original
  code compiles to the original bytes. In the port it reads the bug's switch, which `applyBugSettings` sets from the
  settings at startup and when the settings file changes, so both behaviours are in one binary.
  ```c
  gfxSetPrimPtr(FIX_BUG(evtTypeDrawModeUnreserved) ? (u8 *)prim + sizeof(DR_MODE) : prim);
  ```
- Until a function is decompiled, its fix lives in a patch row (`src/patch.c`) under the same id and macro, so the
  registry does not change when the C replaces the translation.
- `src/bugs.tsv` is the one source (`cmake/bugs.cmake`): `BUG_<id>` per row in `bug_ids.h` at configure, and at build
  time the `bugEntries` table (id, description, whether a `FIX_BUG(id)` is in the code) from the registry and a scan of
  `src/` and `include/`.
- The ctest `bug-registry` fails on an id used in code but missing from the registry (the compile fails on it too). A
  registry entry with no `FIX_BUG` use is listed, not a failure: most entries record a bug the port reproduces with no
  fix written yet (the fixed behaviour is "Not determined", or the original is reproduced automatically by the heap
  layout), and they stay in the registry as the record of what the port reproduces.

## Setting
Each registry row has a category, and each category one switch on the GAMEPLAY page:
- breaking: the bug crashes, locks up or loses progress. `play.fix_breaking_bugs` (BREAKING BUGS).
- behaviour: the bug changes what the game does, nothing more. `play.fix_behaviour_bugs` (OTHER BUGS).

Both are on in the vanilla+ preset (the default) and off in original. A switch covers only its category's entries
with a fix in code. Memory-class bugs that would crash on PC are reproduced with the switch off as the PS1 value, never
as a crash.
- Bugs whose fix changes saves, random number use or timing are marked in the description; changing them during a game
  is allowed and logged.
- Tests, the replay and the phase comparisons run the original preset, both switches off.
