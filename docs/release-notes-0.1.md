# Kichijoji 0.1, public beta

Kichijoji is a native Windows and Linux port of SMT1 (PlayStation 1). You need your own copy of the game (Japanese
release, SLPS-03170, as a .cue/.bin, .chd or .ecm image, plain or in a .zip or .7z). No game data is included.

## Running it

- Windows 10 or 11, 64-bit, with a Direct3D 12 or Vulkan graphics card: unpack the .zip and run the exe.
- Linux, 64-bit x86 with glibc 2.35 or later and Vulkan: run the .AppImage. Without FUSE, start it with
  `APPIMAGE_EXTRACT_AND_RUN=1`.
- On the first start, pick the disc image and optionally the English patch (.xdelta). The game data is built for you.
- macOS is not supported.

## Presets

- vanilla+ (the default): bug fixes, save states, autosave, V-Sync, rumble, frame interpolation and movie subtitles
  on, plus speed settings, retry a lost battle and difficulty options.
- original: plays like the PlayStation 1 game.

All settings are in the game's CONFIG menu.

## Features

- Frame interpolation up to the display's refresh rate (144 Hz and above), with no added delay.
- Widescreen at 16:9 and 21:9 with a field of view setting.
- Internal resolution scale up to 8x, texture filtering, true colour, CRT filter, aspect ratio, overscan crop, brightness.
- English patch support, including English movie subtitles. One executable plays both languages.
- Memory cards, save states, and an autosave on every room change.
- After a crash, the crash screen offers Restart, which resumes from the last autosave.
- Keyboard and gamepads together with rebinding, controller hotplug, rumble.
- Signed automatic updates with a prompt to restart.

## Crash reports

Crash reports are on by default and the first start asks. Turn them off on the ONLINE page of the CONFIG menu
(Crash reports). With them off, the report is only written to a file in the logs folder.

A report holds the version, OS, GPU and driver, settings, the crash kind and address, the stack, the game state (map,
position, event and battle state) and the last 200 log lines. User and computer names are removed. No disc or game
data is sent. Details: docs/errors.md.

## Known issues

- This is a beta: expect rough edges, and keep a backup of your memory card saves.
- The English patch's compiled code is still part of the exe as translated machine code, not rewritten as C. It plays
  correctly but is a known gap.
- Original game bugs that would crash the port are fixed in every preset. Other original bugs are fixed in vanilla+
  (BREAKING BUGS and OTHER BUGS on the GAMEPLAY page) and kept in original, as the game had them.

## Reporting bugs

Open an issue with the bug report form: https://github.com/tge-was-taken/kichijoji/issues/new/choose

Include the version from the title screen, your OS and GPU, the preset and disc language, and kichijoji.log. The log is in
the logs folder next to the game on Windows and in the Linux archive, and in `~/.local/state/kichijoji/logs` when you run
the AppImage. For a bug you can reproduce, attach a save state too.
