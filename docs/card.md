# Memory card storage

Code: `src/card.cpp` (natives included), `src/card_store.cpp`; tests: `tests/card.cpp`, ctest `save-load`.

## Goals
1. A save the game reported as done survives any crash or power loss after that point.
2. A save interrupted part way leaves the previous card intact.
3. A damaged card file is never shown to the game as an unformatted card, so the game's own "format?" prompt cannot
   overwrite it.
4. Every problem is shown to the player with the file path and logged (docs/errors.md).

## Card file format
Raw 128 KiB image (`.mcd`/`.mcr`, 16 blocks of 8 KiB, 128-byte frames), the format emulators share, so cards move
between the port, Redux, DuckStation and others. Import of other container formats (.gme, .vmp) is optional, read only.

## Writing
- Commit points: the game's save operation ends (the card write of a file completes, for libcard a file close or the
  last frame of a write call), not every frame. Writes in between change only the in-memory image.
- A commit writes the whole image to `NAME.mcd.tmp` in the same folder, flushes it to disk (fsync / FlushFileBuffers),
  then replaces `NAME.mcd` atomically (rename on POSIX, followed by an fsync of the folder; ReplaceFileW or
  MoveFileExW with MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH on Windows).
- Before the replace, the previous `NAME.mcd` becomes the newest backup: `saves/backup/NAME.1.mcd` to `NAME.N.mcd`
  (N = 5 by default, a setting), rotated, only when its contents differ from the newest backup.
- Commits run on a worker thread from a copy of the image, so the game thread never waits on the disk. A new commit
  waits for the previous one; at exit the last commit finishes before the process ends. The crash handler does not
  commit: a half-finished save stays out of the file.
- Errors (disk full, read only, permission) leave the old file in place, are logged, and are reported to the game as a
  failed write, so it shows its own failure message; the port also shows the reason and path once.
- A lock file (`NAME.mcd.lock`, held open for the run) stops a second instance from writing the same card; the second
  instance runs with the card read only and says so.

## Loading and validation
- At start: size exactly 128 KiB; header frame ("MC" and its checksum); every directory frame's checksum; chains
  consistent (no loops, no block used twice, sizes match chain lengths). Game-specific checks may be added per game (a
  save's own checksum) through a per-game hook.
- A leftover `NAME.mcd.tmp` from a crash is deleted when `NAME.mcd` is valid; if `NAME.mcd` is missing or invalid and the
  tmp file validates, the tmp file is used.
- Invalid card: the game sees "card error" (as a broken card on hardware), never an unformatted card. The port shows
  which check failed and offers: restore the newest valid backup, open the saves folder, or continue without a card.
  Formatting stays the game's choice only for a card that is valid and unformatted (all zero is treated as unformatted
  only when the file was created by the port).
- Missing card file: an unformatted new card; the game offers to format it on the first save, and the format is the
  first commit.

## Tests
- Fault injection at every step of a commit (after tmp write, before flush, before replace, during rotation): the card
  on disk is always the previous or the new image, never a mix.
- Truncated, zero-length, wrong-size, bad-checksum and looped-chain files: detected, reported, never formatted.
- Backup rotation and restore.
- Read-only folder, full disk (a small tmpfs), second instance holding the lock.
- A game-driven save and load through the scene driver on both Linux and Windows.

## SMT1 specifics
- Card 1 is `saves/memory-card.mcd`; card 2 is not used by the game.
- The game's save steps (`savSave*`, `savSusp*`, `savLoad*`) go through the port's libmcrd natives; the commit point is
  the end of each call that changes the card.
- libmcrd semantics, measured in Redux (Lua log of every MemCard call, `driver/redux/lua/card.lua`, for a
  save to a formatted empty card, a blank card and a load): MemCardExist, Accept, ReadFile and WriteFile return 1 and
  report through MemCardSync (command 1-4 and result); MemCardGetDirentry, CreateFile, DeleteFile and Format are
  synchronous and return the result itself (0 ok), with nothing for MemCardSync. The first Accept after the card is
  inserted returns 3 (new card), later ones 0; an unformatted card returns 4. The port's sequence matches Redux's
  but for the number of idle Exist polls (Redux's commands take frames, the port's none).
- `ctest -R save-load`: a new game saves from the dungeon corridor (`field 1 8 61 5 0`, then the driver's `save` item)
  to a missing card file, which the game formats first, and a second run loads it from the title (`title`, `load`) and
  arrives one step back facing the other way (61, 6, dir 4), where savStoreLocation puts it, then returns to the title
  (the HUD task's read past its table). The `save` item joins
  the hero when the party is empty: the save data needs at least one member (savMakeFileInfo), else the game writes
  its buffer unbuilt and later reads the file as damaged.
- The suspend slot (docs/settings.md) is a separate file beside the card. It uses CardStore with its own file check and no backups.
- The autosave (`saves/autosave.auto`, docs/settings.md "Autosave") is the suspend record QUIT writes, in its own file
  beside the card through CardStore, with its own lock and no backups. The LOAD GAME list shows it as a fourth row.
