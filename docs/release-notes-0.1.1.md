# Kichijoji 0.1.1

A beta update to 0.1. See docs/release-notes-0.1.md for requirements, crash reports and how to report bugs.

## New defaults (vanilla+)

- Internal resolution and widescreen are now auto: the resolution fits the window (up to 8x) and widescreen matches the
  display (16:9 on 16:9 and 16:10 screens, 21:9 on wider ones, off on 4:3).
- Dithering off, bilinear texture filtering, subpixel geometry, sharp bilinear screen filter and a 100% wide field of
  view. The original preset keeps the PlayStation 1 values.
- 0.1 wrote every setting to settings.toml, so an existing install keeps its old values. To get the new ones, pick
  VANILLA+ in the PRESET row of the GAMEPLAY page.

## Fixes

- Widescreen: the area beside the text box no longer flickers, the gray fill is gone, and fades and the dream haze
  cover the wide picture.
- Setup: the folder list no longer collapses in large folders, a Browse button opens the system file picker, paths can
  be typed, and mouse and Tab move between controls. A disc image that is not a PlayStation 1 disc gets a clear message.
- Windows: the console window no longer opens. Set `debug.console = true` in settings.toml to show it.

## Known issues

- At internal scale 7 or 8 (auto on a 4K screen), heavy full-screen effects such as the dream haze can drop below
  144 fps on entry-level GPUs. Lower RESOLUTION on the RENDER page if that happens.
- The game's own suspend is still labelled "Quit" in the English patch, above the port's "Quit game". Both work: the
  first saves and returns to the title (CONTINUE resumes), the second closes the game.
