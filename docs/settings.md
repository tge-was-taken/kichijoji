# Settings

Settings live in `settings.toml` beside the executable, written with every setting's description as comments on the first
windowed run. `kichijoji --write-settings=FILE` writes the full list with defaults (the package ships it as
`settings.example.toml`); that file is the reference for keys and values. This document describes how the settings are
built.

## Architecture
- One `Config` struct with typed groups (`display`, `render`, `audio`, `input`, `play`, `language`), parsed once.
  Order: defaults, then `<game>.toml` beside the executable, then command-line options. Command-line values are not
  written back. Headless runs ignore the TOML unless given `--settings=FILE`, so tests run on defaults.
- One settings table: key, type, range or enum names, default, label text id per language, page, description text id
  per language (the setting and each value), preview kind (below), and the function that applies it. The TOML reader and writer and the in-game menu all read the table. TOML through toml++ (pinned in
  setup.cs). Unknown keys warn and are kept on write; out-of-range values clamp.
- Every setting applies live when changed in the menu, unless the table marks it as title-only (language) and the TOML
  file is rewritten.
- Each setting belongs to one of three kinds, which decides where it is implemented:
  1. Output: works on what the game drew or played (present, renderer, mixer). No game knowledge.
  2. Input: works on what reaches the pad buffer. No game knowledge.
  3. Game: changes game behaviour through a canonical function replaced natively or a patch row; needs IDB research
     per game and a scene-driver test per setting.
- Two presets: vanilla+ (the defaults) and original, which reproduces the original game exactly. Headless runs apply
  original first, so renderer and audio tests and the replay run on it and must stay as they are.

## SMT1

### What the game has (combined.i64)
- Options screen: cfgOpen, cfgProc, cfgDraw, cfgInitRows, cfgReadPad, cfgSave, cfgLoad, cfgInitDefaults. Rows:
  message speed (cfgMsgSpeed), battle message speed (cfgBattleMsgSpeed), battle effects (cfgBattleEffect), auto map
  (cfgAutoMap), auto battle (cfgAutoBattle, btConfigAutoModeTexts: attack, repeat attack, repeat defend), sound
  (cfgSound, sndSetStereo/sndSetMono), auto recover (cfgAutoRecover). Opened from the system menu
  (bootSysMenuConfig) and the camp menu (Camp_Config_Proc).
- Title menu: ttlMenuCreate, ttlMenuProc, ttlMenuTexts, ttlMenuEnabledInit.
- The game loop waits VSync(2): 30 frames per second. No voices. Digital pad only. No difficulty setting.

### Display, audio and input
In: `include/config.h` (groups `display`, `audio`, `input`, `play`), the settings table `src/settings.cpp` (key, type,
label, description, value descriptions, range, preview kind, Config field), `settings.toml` beside the executable with each
setting's description as comments (written with the defaults on the first windowed run, never with command-line
values), `--settings=FILE` and `--GROUP.KEY=VALUE` (`--scale=N` is `--display.scale=N`). The window polls the file's
time once a second and applies a change at once; a file that does not parse is logged and the previous settings stay.

| Key | Values |
|---|---|
| display.screen_mode | auto (default: borderless, windowed headless), windowed (original), borderless, fullscreen (exclusive at the desktop resolution); Alt+Enter switches windowed and borderless and writes it |
| display.scale | auto (default: the largest multiple that fits the display's usable area, fitted again on display changes; 3 headless), or 1-8, window size in multiples of 320x240 (288x216 with the overscan crop) |
| display.vsync | false (present at once: mailbox, else immediate), true (SDL_GPU_PRESENTMODE_VSYNC) |
| display.fps_cap | display (default: up to the display's refresh rate), or 30-360: images shown per second at most with frame interpolation, each placed at its own present time (a 30 fps game at 144 Hz: 144 per second; 30: none between frames). The window presents at that rate, the last image drawn again while nothing moves (a copy would let the GPU clock drop and miss the next new image). A GPU that cannot keep up gets fewer, evenly apart: whole refreshes apart with V-Sync, a little over its own time without (for VRR displays). With V-Sync a cap shows a whole number of refreshes per image, the nearest (30 at 144 Hz: 5 refreshes, 28.8 per second). Without V-Sync, images (or game frames without interpolation) slower than the display's VRR minimum are presented 2 or more times each, evenly apart, so the rate stays in the VRR range (30 on a 48-144 Hz TV: 60 presents a second); repeats are copies, not images drawn in between, as a cap or a GPU that cannot keep up limits the images drawn. The VRR range comes from the display's EDID (HDMI Forum or AMD FreeSync block, or range limits with continuous frequency); without one 48 Hz is assumed (logged at startup). The options screen steps through 30, 36, 40, 45, 48, 50, 60, 72, 75, 90, 100, 120, 144, 165, 180, 240, 360; with V-Sync only those the refresh rate shows evenly |
| display.aspect, display.integer_scale | original 4:3 or stretch; whole factors only |
| audio.master_volume, audio.movie_volume | 0-100 %: the device stream's gain; the CD audio in the SPU mix |
| audio.mute_unfocused | gain 0 while the window has no focus |
| audio.output_device | playback device name; empty (default) or not connected plays on the system's default |
| input.key_BUTTON, input.pad_BUTTON | SDL key names and SDL gamepad button or axis names per pad button |
| input.confirm | circle (original) or cross (Circle and Cross swapped) |
| input.stick_as_dpad, input.dead_zone | left stick as the D-pad; 10-90 % of its travel |
| play.fix_breaking_bugs, play.fix_behaviour_bugs | fix one category of bugs each (docs/bugs.md) |
| language.subtitles | the English patch's movie subtitles (OP01, OP02_A, G_OVER00) on the English disc (the patched PS1 game shows them, so original too) |

The original preset is the original game: the WAV dump, the replay and every test run on it (headless runs apply it and
read no settings file).

### Renderer and screen
Part 1 in: group `render` in `include/config.h` (`RenderSettings`) and two rows in `src/settings.cpp`, both with
preview kind compare, applied live: the window passes a changed file to `Renderer::requestSettings`, which takes effect
at the next `DrawSync` with VRAM kept.

| Key | Values |
|---|---|
| render.internal_scale | auto (vanilla+: the smallest whole multiple of 240 lines that covers the window, up to 8, refit when the window or display changes), 1-8 (the VRAM target at N x 1024 by N x 512); 1 (original) is the PS1's exact path |
| render.dithering | original (the PS1's 4x4 pattern), off (true colour, 8 bits per channel, no pattern) |

- The two are independent. "original" at a scale above 1 dithers in blocks of one 1x pixel, so the downsampled image
  equals the PS1's; the pattern shows as larger squares. "off" is the only way to drop the pattern.
- Readback (`StoreImage`, `--dump-frame`, a settings change) takes the top-left target pixel of each VRAM pixel. Draws
  cover that pixel exactly as at 1x and read the top-left texture pixel of the texel the PS1 reads there, so VRAM read
  back from any scale equals 1x VRAM, also where the game draws into VRAM and textures from it.
- True colour differs from the PS1 by at most one 5-bit step where shades are 0x80 or less; brighter modulation doubles
  an 8-bit texel about 3% above the PS1's and drifts up to two steps.
- `--dump-screen` writes the screen shown at a `--dump-frame` as `screen-N.png` at the internal scale.
- Checks: renderer tests (a scaled target reads back the 1x sample at 2x, 3x, 4x and 8x; true colour within one step
  and undithered; a settings change keeps VRAM), ctest `gpudump-battle-4x` (Redux's VRAM at 0 pixels from 4x), the
  Windows script's 4x dump play and 4x window.

Part 2 in: `render.geometry_precision` (`GeometryPrecision` in `RenderSettings`), preview kind compare, applied live
at the next `DrawSync` like the other two.

| Key | Values |
|---|---|
| render.geometry_precision | original (corners at whole PS1 pixels, the PS1's exact path), subpixel (GTE corners at their sub-pixel place) |

- "original" is today's path: the GTE natives give the game and the replay the same values (replay 39696 of 41201 as
  before), the screen table is not allocated and each SXY store costs one test of an empty vector.
- With subpixel, RTPS and RTPT also keep each point before its rounding to whole pixels, and an SXY store (SWC2 in
  translated code, `RotTransPers4`) records it by the game address it was stored to. The OT walk looks
  up each polygon vertex word's address: a point stored this frame or the last one whose SXY word still equals the
  packet's word gives the vertex its fraction; anything else (the game moved or edited the vertex, 2D polygons,
  sprites, lines) keeps the integer value. A polygon with one such vertex is drawn sub-pixel as a whole, interpolated
  by the rasterizer instead of the PS1's edge walk, so both triangles of a quad meet on one edge. Culling (the 1023x511
  limit) stays on the integer values.
- Works at any internal scale; at 1x it only moves which pixels a polygon covers and how its texture maps by less
  than a pixel, so it shows above 1x.
- GPU dumps hold only the GP0 words, no screen table: a dump plays with original geometry whatever the setting.

Part 3 in: `render.texture_filtering` (`TextureFiltering` in `RenderSettings`, preview compare, applied at the next
`DrawSync`), and three display rows drawn by the present shader (`DisplaySettings`, preview live, applied at the next
present).

| Key | Values |
|---|---|
| render.texture_filtering | nearest (original), bilinear (textured 3D polygons only) |
| display.brightness | 50-200 %: each channel to the power 100 / percent; 100 (original) is the screen as drawn |
| display.overscan_crop | none (original), safe_area (the middle 288x216 of 320x240, still 4:3) |
| display.screen_filter | nearest (original), sharp_bilinear (vanilla+; whole pixels blend only in the band between two); crt (part 4) |

- Bilinear needs the screen table as subpixel does, so it is on when either setting asks for it: a polygon with a
  vertex word in the table is 3D. Its textured polygons get the vertex flag `filtered` and the quad's UV range
  (`DrawVertex::uvLimits`); the draw shader takes four taps around the interpolated UV (texel centers at whole UVs, as
  the PS1's walk rounds), clamped to that range, then wrapped by the texture window. Transparent (word 0) taps weigh 0;
  the pixel is drawn where the rest weigh at least 0.5, the colour renormalized, STP from the heaviest tap.
- GPU dumps have no screen table, so a dump plays with nearest textures whatever the setting.
- Nearest present: target pixel x of a picture `area.w` wide shows screen pixel `crop.x + (2x + 1) * crop.w / (2 *
  area.w)` in integers (same for y): the pixel under its center, a center exactly on the edge between two taking the
  right or lower one. SDL's nearest blit, used before, rounds those ties by float error and differs between dzn and
  D3D12, so the window is defined by this rule instead. At a whole display scale without crop each screen pixel fills
  a block of the same size.
- Sharp bilinear: a screen pixel fills the whole target pixels inside it; only the band of target pixels across the
  edge between two (1 / factor wide, factor the whole scale) is interpolated. At a whole scale it is nearest.
- Brightness lifts or lowers the middle shades; black and white stay. Overscan crop shows the middle 90% in each
  axis; integer scale uses the cropped size, and the window is the cropped size times `display.scale` (288x216 per
  step), so the picture fills it at an integer scale too.
- `--dump-window` with `--dump-frame` writes `window-N.png`, the frame as the window shows it at `display.scale`.
- Checks: renderer tests (bilinear blends 3D only, transparent texels weigh 0, nearest leaves the table off; nearest
  present against a CPU copy of the rule at 1x and 4x screens in six window sizes with downscale and odd sizes, five
  display settings; a whole display scale repeats each pixel; sharp bilinear pixels inside a screen pixel's interior
  equal nearest and blended ones lie between their neighbours; crop and brightness), on dzn and on D3D12 (Windows),
  ctest `filter-dungeon` and its Windows line (7198 polygons filtered in 120 frames on D3D12).

Part 4 in: the screen filter crt and two rows for it, preview live, applied at the next present.

| Key | Values |
|---|---|
| display.screen_filter | adds crt: Real CRT Phosphor v1.4.3 (gunkun) |
| display.crt_mask | grille (aperture grille stripes), slot (slot mask) |
| display.crt_curvature | flat, subtle, normal, strong (tube curvature 0, 0.05, 0.15, 0.3, the shader README's values) |
| display.crt_intensity | 0-100 %, default 100: post mixes the plain picture (the box pass at the tube's warp) with the filter's |

- `CrtFilter` (`src/crt.cpp`, `src/shaders/crt/crt_*.frag.hlsl`) runs the shader's passes after the crop and brightness:
  box, soft, kern, signal, vblur and glow at the PS1's size (320x240, 288x216 with the safe area), beam and rgb (the
  mask) at the picture's size, post (post_h and post_v as one 2D blur) into the picture's rectangle of the window
  with black around it. The box output keeps its own texture, so post can mix it in by `display.crt_intensity` (0 is
  the plain picture). Render targets keep the preset's formats (8 bits per channel, or 16-bit float where it asks for
  a float framebuffer). Dither (Mega Drive patterns) and afterglow do nothing at the PS1 presets' values and are not ported.
- The box pass averages each internal scale block in linear light, as the shader's upscale presets do, so the later
  passes see one texel per PS1 pixel and the CRT picture is the same at every internal scale.
- Parameters are its PS1 presets: `presets/4K/4k-ps1` when the picture is at least 1620 lines tall (halfway between
  1080 and 2160), `presets/Ally/ally-ps1` (1080p) below; slot uses the `-slot` presets' mask (slot, pitch 3). The rest
  of its parameters keep their preset values and are not settings.
- Sampling: the CRT passes read with SampleLevel. The DXC that shadercross vendors, built with GCC 14.2 at -O2, gave
  every `Texture2D<float4>` a u32 component type, so DXIL with a sample failed validation (DirectXShaderCompiler issue
  9014); `tools/setup.cs` now builds it with `-fno-if-conversion`.
- `--dump-window=WxH` writes `window-N.png` at that window size instead of `display.scale`.
- Checks: renderer tests (black outside the picture; a 4x screen of 4x4 blocks gives the 1x picture exactly; on gray
  each channel leads by half in its own stripes; slot differs from grille; strong curvature blacks the corners; brightness
  150 lifts the picture; intensity 0 equals the nearest picture), on dzn and on D3D12 (Windows), and the Windows script's 4x slot crt window.

Item 2a: frame interpolation and widescreen (RENDER page, preview live, applied at the next `DrawSync`).

| Key | Values |
|---|---|
| render.frame_interpolation | false (original), true (vanilla+): images between the game's frames, up to display.fps_cap; adds a few ms of delay (below) |
| render.widescreen | off (original), auto (vanilla+): matches the display's aspect, 4:3 or taller is off, up to 2:1 is 16:9, wider is 21:9; 16:9 (428x240), 21:9 (560x240) |
| render.wide_fov | percent 70..100 step 5, 100 with both presets (85 for a bare renderer): the 3D field of view with widescreen on |

- Kept frames (`src/redraw.cpp`): a fill of at least 256x224 (the game's ClearImage of the back buffer) starts one;
  each draw inside its area is kept with its GP0 words, the state before it and its vertices' screen table points.
  A write into the area other than a kept draw (an upload, a copy that is not onto itself) spoils the frame, which
  then shows as VRAM has it. The game moves 2x1 at 0,0 onto itself each frame; that copy keeps the frame.
- Images between frames: 3D polygons re-projected through GsWSMATRIX slerped and lerped between the two frames'
  views (cuts past 1500 units or 100 degrees are not interpolated; an unchanged view keeps the frame's own
  vertices) and clipped to a 1023 x 511 guard band in the moved view, so the GPU's size limit drops none. A point
  moves by the difference between the camera there and the frame's view (as an orthonormal rotation), so at the frame
  it is the GTE's own; it is rounded as RTPS rounds (`getRtpsWord`: IR1, IR2 and SZ3 truncated, the UNR quotient), as
  are the near clip's points on clipped edges, so moved polygons, clipped pieces and the frames share their edges. With widescreen the near clip (`near_clip.cpp`) also adds the parts
  of near polygons outside its own guard band as hidden pieces (off screen in the frame, in their own packet area),
  so the floor beside the lower HUD stays covered while walking and turning. 2D draws moved by their own move against
  the frame before (paired by OT walk, OT entry and place in it) or their OT entry's most common move.
- Delay (with the window's present slots): every image is drawn between the two newest finished frames A and B, at
  position (slot - delay - A's time) / (B's time - A's time). A frame's time is the place of the vblank its last draws
  were submitted at (`Display::finishFrame`), so motion keeps an even pace when frames are 2 and 3 vblanks apart. The
  delay is the longest a frame or its images took to be set after that place in the last 1-2 s, plus 2 ms; raised at
  once, lowered 2 ms a second. The PS1 shows a buffer the frame after it is drawn, so a frame's time is about a frame
  before the old due; the added latency is the delay less that frame, the jitter of the vblanks plus 2 ms. SMT1 on
  WSL at 144 slots/s: delay 34-41 ms on the map and 43-48 ms in the dungeon (30 fps frames, 33.4 ms). Without it the
  images toward frame N came after N-1 was shown (the first slot repeated N-1) and their positions used an average
  frame period: steps 0.2 frames off at p1/p99; with it 0.005 (map) and 0.01 (dungeon).
- Count: the display's refresh rate times the game's frame period, rounded up less 0.05 (29.97 fps on 60 Hz is one
  image a frame), the period an average of the vblanks between frames (so headless runs are deterministic); at 60 Hz
  and the game's 30 fps one image, at 144 Hz four, at 165 Hz five. Image i of n is due (i + 1) / (n + 1) of the
  period after its frame, so the frame and its images are evenly apart up to the next frame.
- Frame timing (`Display`, `src/display.cpp`): the vblanks come in bursts at the audio device's callbacks (10 ms on
  Windows), so frames are set 30, 30, 40 ms apart. Each frame is due at its vblank's place on a steady timeline
  (vblank n at n / 59.94 Hz) plus the lateness of the latest frames, which sinks 2 ms a second; a later frame is
  shown at once and moves the timeline. A frame set early waits for its time and the images of the frame before it
  stay; the renderer's set wakes the window (`PlatformEvent::frame`).
- Widescreen: the kept frame is drawn again into a target of the screen's width, 3D polygons with the scissor across
  the whole width, the rest centred. Frames that are not kept (VRAM read back, movies) show 4:3 in the middle with
  black sides. The window, integer scale and overscan crop (90% of the width, rounded down to even: 384 of 428) use the
  screen's width. With the safe area the frame art and the HUD panels move out only by the margin less what the crop
  hides (32 of 54 at 16:9), so they stay in the picture shown.
- Frame art (`hudViewFrameTask`, `addWideFrameArt` in `src/patch.c`): the view frame's pieces left of the 4:3
  centre move left by the margin and the others right, so the sides and corners sit at the screen's edges and the top
  and bottom bars stretch. 2D draws before it are clipped to inside its 16 pixel width, as the bezel hid them (the
  battle's moon and MAG panels sliding off). Below a 3D view (the rows past the 3D draw area) the sides widen up to the
  panels, with the sides' inner edge left in place beside them: the 3D draws reaching below the draw area are drawn
  again there (decoded once, the right side a copy), over the frame's own fill (its `ClearImage` colour) where they
  leave gaps. The game projects
  the whole view and only the draw area clips it, so the floor and walls continue under the panels. The 2D map's backdrop
  (`m2dDrawBackdrop`) stretches the same way. The HUD panels (`addWideHud`: moon, money, MAG, compass and area name,
  encounter gauge) move to the wide picture's edge on the side of the centre they were on the frame before, with the
  2D draws inside them after them (their text); one across the centre (compass, the field's gauge) and the party
  panel stay.
- Pictures over the 3D (shops, hospital, church, events) and over the 2D map (the dream road's event picture): opaque
  2D draws after the 3D or the map that cover its rows in the columns just inside the 4:3 frame art mark the frame
  covered (`addCover`). Black bars then fill the wide sides and the
  16 columns the 4:3 frame art held (the wide frame art has left them), and the HUD panels return to their 4:3 places.
  Check: ctest `wide-shop` (the antique shop at 16:9).
- Screen copies (the dream hall's haze): the game copies the 3D view of the frame just drawn into spare VRAM
  (`MoveImage`) and draws it back half blended over the next frame. Each such copy also takes the wide frame's pixels
  into a wide copy (out to the wide frame art where the copy reaches the 4:3 frame art), and a draw of the copied
  pixels keeps its 4:3 place with a piece on each side that continues its texture mapping into the wide copy. Images
  between frames that draw such pieces are drawn with their submit, not held for the window. Check: ctest `wide-haze`.
- Cells: `dngBuildView` bounds the cells `dngFloodVisible` may reach with a mask per view (`dngViewMasks`, 11x11
  around the player), cut to the 4:3 view. With widescreen the masks widen by 2 cells in front of the player
  (`setWideViewMasks` in `src/patch.c`); the flood still stops at walls. In the 3D window's rows
  (`primitive_match --coverage`, 21:9, `walk_dungeon` frames 250 and 290, `battle` frames 600 to 1000) the 3D covers
  |x| < 214 at 98 to 100% and |x| 214..279 at 100% (battle), 99.9% (frame 290) and 82.5% (frame 250, where the rest
  is the lift door, drawn without the GTE). Before, |x| 214..279 was 68 to 83% walking and 42% in battle.
- Field of view: with widescreen on, RTPS and RTPT divide by H * 100 / render.wide_fov (`Gte::viewPercent`, set by
  the renderer at `DrawSync`), as does the re-projection's view distance; the H register keeps its value. Battle
  demons are 2D and keep their size. At 85, `walk_dungeon` frame 250 covers |x| 214..279 at 94.5% (82.5% at 100).
- 2D map (`m2dDrawMap`, patch in `src/patch.c`): the tiles past the 4:3 grid are drawn as wide only draws after
  the grid's. The 4:3 camera keeps the 20 columns inside the area (`m2dInitScroll_tbl`: the hero's clamp columns, 9
  columns left and 10 right of them) and never shows a column outside it, so the wide view stays inside the area's
  columns where the area is wider than the screen and is centred on it otherwise, with black past the area's columns
  (Kichijoji, 30 columns, at 21:9's 35). The tiles, the glow (`Map2DhuDsp`) and the hero marker move by the same shift.
  Areas: Kichijoji x 41..70 and Yoyogi x 73..118 on one map (each the other's neighbour past its edge), the two
  regions on the second map x 3..109 and 0..110 (both wider than 21:9). Off, the map's packets are the original's.
- `--dump-screen` with interpolation also writes `screen-N-i.png`, the images between frame N and the next.
- Checks: renderer tests (2D half move, 3D re-projection against independent math, due times, wide 3D across and 2D
  centred, frame art at the edges with its sides below 3D, HUD panels at the edges, a spoiled frame falls back, wide
  pictures keep their aspect), ctest `interpolation` (dungeon and 2D map walks get an image between two frames unlike
  both; none when off).

### Speeds and retry battle
Battle speed (`play.battle_speed`: standard, fast, max, skip; `BattleSpeed` in `config.h`, applied live through
`applyPlaySettings`, read by the game code as `smtGetBattleSpeed()`). Standard calls the game's own functions, so the
game is byte identical. The hooks are call redirects (`src/redirect.tsv`, targets at the end of `src/patch.c`):

| Value | Messages | Animations |
| --- | --- | --- |
| fast | `msgWinUpdate`'s battle message speed reads quick (`msgGetBattleMsgSpeed`): the text shows whole | Enemy entrance and attack animations advance 2 ticks a frame (`animAdvanceFrames`, recorded by `btCreateAnim`) |
| max | As fast, and a message that waits for a button goes on by itself after `MSG_WIN_READ_FRAMES` = 15 frames (0.5 s at 30 fps), counted in `msgWinTimer` from the frame the text is complete (`btUpdateMsgWin`) | 4 ticks a frame |
| skip | As fast, and a waiting message goes on at once (mode 1 becomes the auto battle's no-wait mode 2) | The attack animation and the flash are not created (`btGetBattleEffect` reads off) and the entrance runs all its ticks in one frame |

Checks: ctest `battle-speed` (`tests/battle_speed.cmake`) runs two scripts at each value.
- (a) The phase battle script (`SMT_PHASES/battle/script.txt`, random encounter, demons 0 1 2 and the hero, the
  driver presses circle every 8 frames after a 300 frame budget). Standard must stay 743 frames; the result,
  EXP, macca and magnetite are equal at every value; fast, max and skip take no more frames than standard.
- (b) `driver/scripts/battle_auto.txt`: the same fight through the AUTO command (`autobattle` item, no presses).
  Measure: frames from the item start until the hero's EXP is paid, up to the budget (600 frames after the battle
  start). The reward messages wait for a button at standard and fast, so those two reach the budget with no EXP
  (the frames are the budget plus the entrance); max and skip pay it, and the test requires skip < max < fast.

Text speed (`play.text_speed`: normal, fast, instant; `TextSpeed` in `config.h`, applied live through
`applyPlaySettings`, read as `smtGetTextSpeed()`). The game has two message systems, both read the option row
cfgMsgSpeed (0 normal, 1 quick):
- msg* (events, talks, chests, msgBox, the save screen; msgRunTalk drives one message): msgOpen takes its speed from
  cfgGetMsgWaitMode (1 unless the row is quick). msgParse adds the speed to each character's delay, so at 1 a
  character appears each frame (msgDrawPageChars counts the delays down), and wait code 0x801 adds (arg >> 1) + 1
  frames; at 0 msgPrintProc shows every line up to the first prompt at once. The prompt is a line with code 0x805: it
  waits until msgReadPad sees a trigger (msgPrintProc). Holding Cross (after a release) shows the text whole: the
  game's own typing skip. After a prompt with more text, and when the window closes, msgScrollProc scrolls the lines
  away 3 pixels a frame (4 frames a line).
- msgWin (field menus and battle): msgWinUpdate reads cfgMsgSpeed when msgWinWaitButton is 1 (msgWinInit, the field
  menus) and cfgBattleMsgSpeed when it is 0 (BtInitTask): two characters a frame, or the text whole at quick.

| Value | What changes (redirects in `src/redirect.tsv`, targets at the end of `src/patch.c`) |
| --- | --- |
| normal | The reads return what the row at normal gives (`cfgGetTextWaitMode` 1, `msgGetTextSpeed` 0): the game as shipped with its default |
| fast | The reads return quick: the text up to each prompt at once, as the row at quick |
| instant | As fast, and msgScrollProc's scroll step repeats until the lines are gone (`msgScrollText`), so the next text follows in the same frame |

The setting replaces the option row for these reads; the row stays in the save and the options screen, without effect
on text (the options screen shows the setting there). Battle messages follow battle speed only: text speed does not change
cfgBattleMsgSpeed reads, and battle speed does not change cfgMsgSpeed reads. Battle talks run through msgRunTalk, so
they follow text speed.

Hold to skip, at every value: once Circle has been held 10 frames (`TEXT_SKIP_HOLD_FRAMES`, a third of a second,
counted after each pad update in GameLoop), msgRunTalk's pad read (`msgReadPadSkip`) sets the message work as the
game's Cross skip does (released, Cross held) and gives each prompt a Circle trigger. The messages go on until a window
that reads the pad itself (a choice or yes/no window), where a held button is no new trigger (event 4 2 held stops
at its YES/NO window). A press shorter than 10 frames acts as in the game. Field menu (msgWin) messages have no hold
skip; in battle the game already advances on a held Cross.

Check: ctest `text-speed` (`tests/text_speed.cmake`). The phase event script at normal keeps its line (event 0 0 ok,
961 frames; event 0 0 plays a sound and shows no message). `driver/scripts/event_text.txt`: event 20 84 (a picture,
messages 142-148 each with a prompt, the window closes, the event ends), circle every 20 frames, at each value; the
same script with circle held throughout (`press circle 1`). Every run ends the same way (early, map 6 (45, 12),
event idle). The held runs have no press cadence, so they order the values: instant < fast < normal.

Movement speed (`play.movement_speed`: standard, fast; `MovementSpeed` in `config.h`, applied live through
`applyPlaySettings`, read as `smtGetMovementSpeed()`). The game moves the player with counters advanced once a frame;
at fast the step functions run twice a frame, so a move covers the same counter range in half the frames and ends
through the game's own code. Standard calls each function once, so the game is byte identical.
- Dungeon (dngMainProc: dngReadInput, then dngUpdate, then dngDraw). dngMove, dngTurn and dngStartStep set
  `moveSpeed` and dngUpdate calls one step function a frame: dngAnimMoveX/Z add `moveSpeed` (100, 200 with Square)
  to `moveOffset` up to 1000, then dngEndMoveAnim and dngEndStep set the square, count the step (encounter check,
  MoonCountUp3D) and run the cell's event; dngAnimTurn turns `moveSpeed` (128, 256 with Square) a frame through
  1024 (2048 for a turn around), then counts `animFrame` 1 to 5 before the facing is set and the facing event is
  checked; dngAnimSlide (the bump of dngStartStep against a wall) goes 100 a frame to 200, then back at 15 a frame to
  400; dngUpdateDoor opens a door over 10 frames of `procTimer`. A step through a door fades to black in 6 frames
  (fadeOutBlackRect from dngAnimMoveX/Z) and back in 12 (fadeInBlackRect in dngUpdateStepFade).
- 2D map (FieldMapProc): m2dUpdateMove starts a step with `scrollCount` 7 (3 with Cross, `moveSpeed` 2) and the
  scroll per frame; m2dUpdateStep counts it down a frame and at 0 sets the square, counts the step and checks the
  encounter; m2dDrawMap draws the offset `scroll * (8 - scrollCount)` (4 with Cross).

| Redirect (`src/redirect.tsv`, targets at the end of `src/patch.c`) | At fast |
| --- | --- |
| dngUpdate's dngAnimMoveZ, dngAnimMoveX, dngAnimTurn, dngAnimSlide, dngUpdateDoor (`dngAdvanceMoveZ`, `dngAdvanceMoveX`, `dngAdvanceTurn`, `dngAdvanceSlide`, `dngAdvanceDoor`) | A second call in the frame while dngUpdate would still pick that function (the same move animates, the bump or the door runs) |
| fadeOutBlackRect in dngAnimMoveX/Z, fadeInBlackRect in dngUpdateStepFade (`dngFadeOutStep`, `dngFadeInStep`) | Half the fade frames (3 and 6) |
| FieldMapProc's m2dUpdateMove (`m2dStartStep`) | `scrollCount` one lower after the step starts (6, 2 with Cross), the count down m2dUpdateStep makes in every frame but the last |
| FieldMapProc's m2dUpdateStep (`m2dAdvanceStep`) | A second call while the step has not ended |

Only moves the pad starts are faster: the dungeon ones need dngMainProc as the task function and `busy` 0, so a
script command (dngDoCommand), the turn to an encounter (dngEndStep then dngRequestBattle), chests, lifts, warps and
the darkness fade (`moveState` 5 and 6) keep their pace. Squares, walls (dngCheckMove, the 2D move rules), step
counts, encounter checks and step and facing events run once per move as at standard. The random encounter roll
itself depends on the frame (the idle task steps rand once a frame), so a faster walk meets other rolls, as Square
and Cross do in the game.

Check: ctest `movement-speed` (`tests/movement_speed.cmake`) runs the `walk` driver item (driver/README.md) in
`driver/scripts/walk_dungeon.txt` (map 8 from (61, 5)) and `driver/scripts/walk_map.txt` (the 2D map from the home
entrance (50, 8)) at both values. Standard keeps the frames of the build before movement speed (the whole result.txt
was byte identical to that build's); at fast every walk ends with the same status, moves, square, facing, step
count, field mode and event, in fewer frames (the 2D wall walk runs to its budget at both); the last walk of each
script ends in its event.

Retry battle (`play.retry_battle`: off, on; `RetryBattle` in `config.h`, read as `smtGetRetryBattle()`). Off calls
the game's own functions, so the game is byte identical (the hero-alone loss below gave the same result.txt as the
build before retry battle). The setting is read when a battle starts, so a change applies from the next battle.

| Redirect (`src/redirect.tsv`, targets at the end of `src/patch.c`) | On |
| --- | --- |
| BtStartEncount's BtCreateMapEncount and BtCreateDungeonEncount (`btStartMapEncount`, `btStartDungeonEncount`), evtCmdBattle's BtStart (`btStartEventBattle`) | Requests a snapshot, taken at the top of the next GameLoop frame (`updateBattleRetry`) |
| scnUpdateModeBattle's and evtCmdBattle's bootStartGameOver after a loss (`btStartGameOver`) | With a snapshot of this battle and event bit 0xFE clear (the bit makes the loss part of the event), opens the Retry / Give up window and returns 1, so the caller waits as during the game over |

The window is the game's own menu window (`winMenuOpen` with winYesNoCreate's small font kind 4, at (120, 104), 80
wide, no cancel, the selected row blinks). The rows are small font codes: A-Z are 0xAF-0xC8, the space is 0x2F (the
blank glyph after the kana; code 1 is あ). On the English disc the rows are the ASCII strings "Retry" and "Give up", as the English patch's font draws bytes. `updateBattleRetry` reads the answer when the window's work is finished:
Retry kills the window and puts the snapshot back at the frame start, so the battle starts again from its first frame;
Give up runs bootStartGameOver. The retry state (`battleRetry` in `patch.c`) is outside the game blocks, so a restore
keeps it and a second loss offers the window again. Other game overs (dungeon traps, chests, menus, magic) are not
battles and keep the original path.

The snapshot (`src/snapshot.cpp`, `GameSnapshot` in `Runtime`): every game block (`smtTable_blocks`: code, data,
overlays, heap, stack and scratchpad, 2,265,208 bytes), VRAM at 1x (1 MiB, written back with the mask bits off),
the SPU fields `Spu::reset` lists (512 KiB RAM, allocator, voices, volumes, reverb, noise; not the CD audio queue,
movie volume or sample clock) and the GTE registers: 3,838,072 bytes, taken in about 2 ms and put back in about 2 ms
(release). Measured by hashing each part every frame in the hero-alone loss and restoring all but one part:

| Part left out | Effect after Retry |
| --- | --- |
| none | RAM is identical to the first fight frame by frame until the driver's first press (`padState`; the driver presses on absolute frames) |
| VRAM | The first frames show the lost battle (the encounter intro starts from the field view in VRAM); VRAM differs for 117 frames, RAM does not |
| SPU | RAM differs until the end: libsnd reads the voices' envelopes back (`_svm_voice`, `_svm_envx_hist`, `_svm_sreg_buf`), and the lost battle's sounds go on |
| GTE | No difference (kept: 256 bytes, and control registers set once would otherwise carry over) |

CD, pad and vblank state are not in the snapshot and showed no effect: reads complete at once, the pad is rewritten
each vblank and the vblank count must keep going.

Check: ctest `retry-battle` (`tests/retry_battle.cmake`) runs `driver/scripts/battle_retry.txt` (the hero alone in
map 8 at (61, 5), loses the first encounter; the `retry 1` driver item answers Retry once, then Give up) at both values.
Off keeps the battle line of the build before retry battle (`frames=1143 ... bresult=2`) and logs one fight; on logs
`- fight hp=18 mp=0 enemy=228` twice, `- retry 0 retry`, `- retry 1 giveup`, then the game over scene (255) and the
title overlay (7).

### Rumble

`input.rumble` (off, on; `Rumble` in `config.h`, read as `smtGetRumble()`) and `input.rumble_strength` (0 to 100,
default 100, a percent of each motor value). Off sends nothing and the game is byte identical (the check below compares
every result line). On, game events call `smtRumble(event, level)` (`Pad::requestRumble`), which makes a request from the
motor table in `src/rumble.cpp`, scaled by level and strength. The window thread sends it with SDL_RumbleGamepad; pending
requests merge by the larger motor value and duration. A settings change pulses the pad (hero damage at the new
strength), and turning rumble off stops it. The options screen calls `makeRumblePreview` when a rumble row is
focused. Redirects are rows in `src/redirect.tsv`, targets at the end of `src/patch.c`.

| Event | IDB site | Level | Low, high motor at strength 100, ms |
| --- | --- | --- | --- |
| shake | evtPicTask 800266DC animShakeStep (to `evtPicShakeStep`), one request when the shake index is 0. Event command 0x7B (`evtCmdShakeBg`) and dngWarpMenuOpen start it | largest `animShakeStep_tbl1` offset (9 px) * 100 / 10 = 90 | C000, 6000, 400 |
| party_hit | BtAtkDamageApply 8091CB2C BtChrAddField16 (to `btApplyHpChange`), target on the party side and not the hero | 30 + 70 * damage / max HP | 5000, 8000, 150 |
| hero_damage | the same site with the hero; dngApplyTrapDamage 8003ACD4 and 8003ADC0 D1M3DmgCal (to `dngApplyTrapHpDamage`) | the same | 9000, B000, 200 |
| critical | the same battle site when the attacker's command is not 4, 5, 10 (weapon) or 8 (item) and DAChrUseNumGet is 105 (SKILL_CRITICAL) | 100 | FFFF, FFFF, 300 |
| demon_death | BtAtk_Attack 8091B5F8 D1BSubDeadSet (to `btSetDead`), chr 4 and up | 100 | B000, 3000, 400 |

Not hooked: poison step damage (1 HP a step), dungeon sway (continuous), enemy hits.

Check: ctest `rumble-shake`, `rumble-boss`, `rumble-critical` and `rumble-demon-death` (`tests/rumble.cmake`) run a
driver script at off and on (and strength 50 where listed). Off has no `- rumble` lines, and the on result without them
equals off byte for byte.

### Presets

The PRESET row is the first row of the GAMEPLAY page: VANILLA+ or ORIGINAL, neither lit when the settings match no
preset. A preset sets the GAMEPLAY, DIFFICULTY and RENDER pages and V-Sync, integer scale, brightness, overscan crop,
screen filter and rumble; the text language and the other display, audio and control rows keep their values.

| Preset | Values |
|---|---|
| vanilla+ (default) | The defaults: both bug fix switches, save states, autosave, default names, movie subtitles, V-Sync, rumble, frame interpolation and the screen filter (sharp bilinear) on; render internal scale auto, dithering off, subpixel geometry, bilinear textures, widescreen auto and wide FOV 100 |
| original | The PlayStation 1 game as it was: those off and back to the PS1's values (internal scale 1, dithering, geometry, nearest textures, screen filter nearest, widescreen off, wide FOV 100) |

Headless runs apply original before the settings file; `--preset=vanilla+|original` applies a preset after it.

### Save states

`play.save_states` (GAMEPLAY page, on in vanilla+) saves and loads one slot, `savestate.state`, beside the configured card
file (`saves/` when windowed; headless runs need `--card`). F5 saves and F8 loads; on a gamepad hold Back and press
the left or right trigger (Select+L2, Select+R2). The keys are `input.key_save_state`, `input.key_load_state`,
`input.pad_save_state` and `input.pad_load_state` (KEYBOARD and GAMEPAD pages); a gamepad combo is `hold+press`, and
the pressed button does not reach the game while the held one is down. A hotkey works anywhere the game loop runs,
the title included.

The request is taken or loaded at GameLoop's frame start (`updateSaveState` in `src/patch.c`). A state holds game RAM,
VRAM, SPU and GTE state; CD, pad and vblank state are not captured. A notice box shows the result for 3 seconds at
the window's top left: State saved, State loaded, No saved state, or the reason for a refusal:

| Notice | When |
|---|---|
| Save states are off | `play.save_states` off, or no card file |
| Not in the options | the options screen is open |
| Not during a movie | a movie plays (movies run no frame start) |
| Not during card access | a memory card command waits for its sync (the command and the card file are outside the state) |
| State is from another version | the file's format version or layout check differs (game memory holds host addresses) |
| State file is damaged | the size or CRC-32 is wrong |
| State file in use by another copy | another running copy holds the slot's lock |

The file has a 40-byte header (magic `SMT1STAT`, format version, layout check, game ID, payload length, CRC-32) and
the snapshot, not compressed: 3.87 MB, encoded in about 30 ms on the CardStore worker. The slot has its own lock and
atomic write, no backups. Problems are logged.

Driver items `savestate` and `loadstate [AFTER|movie|card]` press the hotkeys (AFTER frames later, at the next movie
frame, or once a card command waits). `ctest -R '^save-state$'` saves and loads in a dungeon, on the 2D map, in event
text, in a battle, in the system menu and in a shop menu and compares the `- state` lines; loads the dungeon's state
from the title; and checks the refusals for a damaged file, another version, save states off, a movie and card access.

### Autosave

`play.autosave` (GAMEPLAY page, on in vanilla+) writes `autosave.auto` beside the configured card file after each room or
map change: a door, a stairway, a map change by an event, entering or leaving a dungeon. The write waits until the
field is idle (no event, battle, menu, step or scene load), so a change during an event or a battle is written when it
ends. It holds what QUIT writes to the card (`savStoreLocation` kind 2, `savCardBuildData`): the location, party,
items and event flags. The card's own files and CONTINUE are unchanged; with the setting off nothing is written, and
an existing file still loads.

Nothing is written where the game would not let the player suspend: while event bit 0xE5 is set (`scnUpdateMap2D` and
`scnUpdateDungeon` then open no system menu on START, so there is no QUIT), and on dungeon tiles whose area
(`dngGetTile`) is 100-111, the areas named 中断セーブ不可 ("suspend save not allowed", text 7 at area + 0x59; CONTINUE
shows that name for a suspend made there). The game itself checks only the event bit. A room change waits until the
player stands where a suspend is allowed.

While the file is written and 1 s (30 game frames) after, AUTOSAVE shows at the bottom right in grey, in the game's
ASCII font (`fontDrawAscii` mode 2 at 248,228, in front of the field's frame).

The title's LOAD GAME list gets a fourth row, AUTO, below FILE3; the list scrolls to show it. AUTO loads without the
confirm prompt (the game's prompt text names a file number) and resumes at the saved place, as CONTINUE does. A card
without a save file, or no card file, still lists AUTO.

`--load-autosave` (the crash screen's Restart) does the same at boot: while it waits, movies end as on START, the
title skips its attract text, and once the title menu task waits for a result `updateAutosaveBoot` (patch.c, at
GameLoop's frame start) applies the record (`savCardApplyData`) and sets the menu's result to resume, as LOAD GAME of
AUTO does. Without a sound autosave the title stays. Test: `autosave` (the booted state matches the written one).

The file has a 36-byte header (magic `SMT1AUTO`, version, game ID, record size, CRC-32) and the 6784-byte record. A
damaged file shows as ERROR DATA on the AUTO row and is not loaded; the other rows still load. Writes go through
CardStore with the slot's own lock, no backups; a failed write shows a notice.

Code: `src/autosave.cpp` (the file), the autosave block in `src/patch.c` (the write at GameLoop's frame start, the
list rows) and its `src/redirect.tsv` rows. Driver items: `load ROW` picks a load list row (4 is AUTO), and each write
logs `- autosave written` with the `- state` line; when the indicator hides, `- autosave indicator frames=N`.
`ctest -R '^autosave$'` checks that a room change writes the file, that the indicator shows at least 30 frames, that
AUTO loads the written `- state`, that an event or a battle delays the write to its end, that a suspend-not-allowed
tile and event bit 0xE5 write nothing, that a damaged file is refused while file 1 still loads, and that the original
preset writes nothing.

### Default names

`play.default_names` (GAMEPLAY page, on in vanilla+) starts the four name entries with the names from the official
guide book Steven Report: hero Kazuya (カズヤ), heroine Yuka (ユカ), Law Hero Yuji (ユウジ), Chaos Hero Takeshi (タケシ).
The game itself has no default names; off (original), the entries start empty. The player can still edit or replace
the name, and the game's duplicate check still applies.

The entry (overlay data0006, started by event command `code_t_2cname` with the slot) keeps the name in `namWork_t`:
`name` (+0x7B4, 18 bytes), `nameLen` and `namePos` (the cursor). The Japanese entry stores each letter as a u16 grid
code (the dialog font index + 1). The English patch changes `namInsertChar`, `namValidate` and the drawing to store
ASCII bytes in the same buffer, with `nameLen` counting bytes. `namCreateDefault` (`src/patch.c`, the `src/redirect.tsv`
row on `code_t_2cname`'s call of `namCreate`) writes the name in the disc's form and sets `nameLen` and `namePos` to
its length, as if typed. `ctest -R default-names` opens each entry on both discs, checks the driver's `- name` line
(the buffer in the entry's first frame) off and on, and writes a screen of each in `build/.../default-names`.

### Difficulty

`play.difficulty` is easy, normal (default), expert or custom. It sets the game's own expert flag (event bit 0xF8) and
five scales, in percent of the PS1's values:

| Value | Mode | Damage taken | Damage dealt | EXP | Macca | Encounter rate |
| --- | --- | --- | --- | --- | --- | --- |
| easy | normal | 75 | 125 | 150 | 150 | 75 |
| normal | normal | 100 | 100 | 100 | 100 | 100 |
| expert | expert | 100 | 100 | 100 | 100 | 100 |
| custom | `play.expert` (default off) | `play.damage_taken` | `play.damage_dealt` | `play.exp_gain` | `play.money_gain` | `play.encounter_rate` |

The five custom numbers run 50 to 200 and apply only with custom. Easy forces normal mode, expert forces expert, and
custom takes the mode from `play.expert`. Under a preset the options screen shows the preset's values in the custom
rows, grey; left or right on one switches to custom, starting from those values. The setting wins over the title's NEW GAME choice and over a loaded
save: `updateExpertMode` (src/patch.c, GameLoop frame start) writes the flag when it differs, so a change applies at
once. Saves keep what the game writes (the live flag). Normal at 100 percent skips every hook below, so it is the
PS1's game.

Expert mode in the game (IDB, all `DAEventBitChk(0xF8)`; the flag is set only by the title's NEW GAME > EXPERT, in
`ttlUpdateTask` 84118320, and never cleared by code):
- `dngUpdateEncount` 8003A87C: no count gain per step. `dngEndStep` 80030508 calls `dngCheckEncount` (per-step roll
  `D1EncRollChk` by the zone's level, 1.5 times that facing a wall, and its attribute) instead of `CheckEncount`
  (10 * rand < count). `dngUpdateEncountGauge` 8002DFA0 takes the gauge from the zone level.
- `BattleEscape` 80919A64: normal makes the 4th ESCAPE after three failures always work; expert does not.
- `BtAtkEemyAct` 8091D744: normal lets an enemy call for help every 3rd turn; expert every turn.
- `evtCmdEnding` 8411B428: expert adds the demon roll in the ending.
- Saves: `savMakeFileInfo` 80061CD4 writes the flag (the list shows EXPERT or NORMAL), `savCardMakeTitle` 80062D40 marks
  the card title. 2D map encounters (`m2dCheckEncount`) are the same in both modes.

Scaled values (redirects of src/redirect.tsv with "difficulty" in the note, bodies in src/patch.c, `smtScalePercent`:
round to nearest, half away from zero, a positive value stays at least 1):
- Damage taken: `btSetDamageArg` (BtAtkDamageApply 8091CB14), party side only, clamped to 9999; instant death
  (`btAtkStatusHit` 1) is unscaled. Chest traps (`dngApplyTrapHpDamage`) and damage floors (`dngApplyFloorHpDamage`,
  dngApplyFloorStatus 8003AF78) go through `scaleFieldDamage`, which stops at HP-1 when the PS1 damage would leave the
  member alive. Poison step damage and trap MP changes are not scaled.
- Damage dealt: the same `btSetDamageArg` on the enemy side (attacks, magic and items), clamped to 9999; instant
  death is unscaled.
- EXP `btGetExpGain` (BattleEndCheck 8091AE64) and macca `btGetMoneyGain` (8091AD94).
- Encounter rate: the dungeon count `dngAddEncount` (`dngUpdateEncount` 8003A898, `DAEncountCal`) and the 2D map
  `m2dAddEncount` (m2dUpdateEncount 80045ABC). The 2D map rolls 10 * (rand & 15) + count >= 255, so the count gain is
  scaled once. In the dungeon the count grows by a gain per step and the chance per step is ceil(count / 10) / 256, so
  the steps to an encounter go with 1/sqrt(gain). To change the rate by a factor f the gain is scaled by f twice, and
  an encounter every 1/f times as many steps follows.

### Options screen
IDB names are combined.i64's; addresses are the PS1's.

What the game has. The options screen is one task (`cfgOpen` 800494D0 creates it with `tskCreate` at 80049518,
work `cfgWork_t` 0x1430 bytes); the field system menu (`bootSysMenuConfig` 800150A0) and the camp menu
(`Camp_Config_Proc` 8111AB88) open it and wait until the task dies.

| Part | Function, call | How |
| --- | --- | --- |
| Frame | `cfgProc` 800495FC | Reads the pad, edits, then draws: `winBoxDrawMode1` (title box 16,16 288x16), heading text 665 ("CONFIG") with `fontDrawString` mode 4 (small font) centred by `gfxCenterRect`, the help box (24,161 272x61), `cfgDraw`, `winDrawGridBox` (the background grid, `winGridInit(grid, 14)`) |
| Rows | `cfgInitRows` 80049A70, `cfgDraw` 80049BF4 | 8 `winBox_t` rows at 16, 32 + 16 * row, 288x16 (`winBoxDrawMode3`), each with a value count. Labels are ASCII strings (`str_MESSAGE_SPEED` 80011248, 17 bytes each) drawn with `fontDrawAscii` mode 2 (8x10) at the box x + 11; values (`str_NORMAL1` 800112D0, 9 bytes, 3 per row) centred in 72 px columns from x 160 (48 px for AUTO BATTLE's three); EXIT centred on the row |
| Colours | `cfgGetLabelColor` 8004A1E0, `cfgGetValueColor` 8004A22C, `cfgGetBlinkColor` 8004A1C0 | The cursor row's label blinks colour 5 and 0 every 10 frames (`blinkFrame` wraps at 20); the chosen value is 5 on the cursor row, 4 elsewhere, others 1 |
| Help | end of `cfgDraw`, `fontDrawString` at 8004A13C | Text `msgGetText1(744..770)` for the cursor row's value (771 on EXIT), large font (mode 5, 12x12), 22 characters a line at 28,165: 4 lines fit |
| Input | `cfgReadPad` 8004A28C | Triggers of Triangle, Circle (repeat), Cross, Square; repeat of the four directions. Up/down move the row (wrap 8), left/right and Circle change the value (wrap), Circle on EXIT saves (`cfgSave`) and closes, Cross jumps to EXIT, Square closes without saving. L1, R1, L2, R2 and Triangle are unused. Sounds `sndPlaySeq` 1 move, 2 save, 3 Cross, 4 Square |
| Storage | `cfgSave` 8004995C, `cfgLoad` 800499C0, `cfgOnKill` 800498EC | The values live in the party record (`pty_ptr`), so in the save; `cfgOnKill` applies mono or stereo |

The title menu (overlay 7): `ttlScreenMenu` 841196A0 draws NEW GAME, LOAD GAME, CONTINUE as letter sprites
(`ttlMenuTexts` 841178C4: x, y, letter indices, count; texts 1-3 at y 134, 158, 182; `ttlTextInit` 8411A4E8 from
`ttlScreenInitTexts` 8411A2A0) and moves a cursor bar with `ttlScreenMoveCursor(work, 3, 134)` (84119858, and
8411967C in `ttlScreenShowMenu`): bar y = 134 + 24 * cursor - 1. Circle is `padTestTrigger(0, 13)` at 841197BC; cursor
0 starts `ttlScreenEnterNewGame`, 1 and 2 load. `ttlScreenWork_t` holds exactly 6 texts and 3 menu text ids, so a
fourth entry needs its text outside the work. The letter texture (10x10 cells, VRAM 576,0) has only A B C D E G H I
L M N O P R S T U W X Y; "Title letters" below adds F J K Q V Z so CONFIG can be spelled. The copyright line sits at y
212-222, so a fourth row at 206 collides; the four rows move up 12 (122, 146, 170, 194). The port's former suspend slot
(`play.suspend`) redirected 841197A0 (`ttlScreenDrawResumeTexts`) and 8411AB98; save states replaced it. The game's own
suspend (the system menu's QUIT, "Quit" on the English disc) and CONTINUE are unchanged; `ctest -R '^suspend$'`.

#### Glyph check
VRAM read after boot (port frame 1140 with the options screen open; Redux on the English disc at frame 700). The font
pages are loaded at boot and stay.

| Font | Draw | Cell | Glyphs (Japanese game) | English patch |
| --- | --- | --- | --- | --- |
| ASCII mode 0 | `fontDrawAscii` | 8x16 | 0x20-0x7E, lower case included (`\` is ¥) | same |
| ASCII mode 2 (option rows) | `fontDrawAscii` | 8x10 | 0x20-0x5F: upper case, digits, punctuation | same |
| Small | `fontDrawStringSmall` (mode 4) | 10x10 | codes 1-237: kana, full-width digits and A-Z, symbols; no kanji, no lower case | same |
| Large (messages, help) | `fontDrawStringLarge` (mode 5) | 12x12 | codes 1-1451: kana, full-width digits and A-Z, symbols, about 1200 kanji, ○ × ■ ▲ ▼ ↑ ↓ | replaced: 0x20-0x7E with lower case plus 22 symbols, in two styles; no kana or kanji |

- The glyph table: SMT1L1ON's font1_0, font1_1, font2_0 (codes 1-1323) checked against the VRAM glyphs. Errors found:
  55-57 are ずぜぞ (table: すせそ), row 316 lacks 節 so 331-336 shift by one (短 is 335), 287 is 石 (table: 右, the real
  右 is 620), 1019 is 泉 (table: 線; 線 is not in the font). Codes 1324-1451 (page 3, 128 glyphs: 築唯賑...損, MAG,
  ※, 10, 11, 12, ■▲▼○×) are not in the tables; transcribed here. The table the port ships must come from the VRAM
  check, not from SMT1L1ON.
- Japanese: a draft of every page name, label, value name, setting description and value description (152 strings,
  the binding rows as two sub-pages) first missed 25 kanji: 有 易 語 拡 網 幅 荷 揺 比 部 補 景 帯 央 境 蛍 縦 郭 床
  震 秒 力 態 窓 線. Reworded (難しさ for 難易度, あみ目, 大きく, 処理が重く, ゆれ, ...) all fit except 語: LANGUAGE
  and JAPANESE stay ASCII. The final draft uses 153 kanji, each checked by eye against its VRAM glyph. Every
  description plus value description fits the help box (22 x 4) with the value text on a new line.
- English: our strings use 73 characters, all in 0x20-0x7E, so the patch's large font has every glyph. Lower case is
  outside mode 2, so menu labels are upper case ASCII as the game's rows are. The Japanese game can already show
  English help with ASCII mode 0 (33 characters x 3 lines in the help box); 81 of our 112 English descriptions fit
  88 characters, the longest is 335, so the menu needs short help texts.
- Button prompts: the large font has ○ × ■ ▲ (filled) and full-width A B X Y, so per-device names are possible glyph
  wise; which texts name buttons needs a scan of the text banks. Left for later.

#### MESSAGE SPEED and text speed
The game's row 0 (MESSAGE SPEED) against `play.text_speed` ("Speeds and retry battle", text speed). The battle row (BATTLE MSG SPEED,
`cfgBattleMsgSpeed`) is battle speed's and outside this table.

| | MESSAGE SPEED row (game) | `play.text_speed` (port) |
| --- | --- | --- |
| Values | NORMAL (0), QUICK (1); `cfgInitDefaults` sets NORMAL | normal, fast, instant; default normal |
| Storage | `cfgMsgSpeed` 8010D1F4 in the party record (`pty_ptr`), so per save; `cfgLoad` and `cfgSave` copy it to and from the options work | settings TOML, one value for every save |
| Set from | options screen (system menu, camp menu); not reachable from the title | TOML, command line, the GAMEPLAY page |
| Read by | `cfgGetMsgWaitMode` 80049284 (1 unless the row is QUICK) in `msgOpenTalk` 80049184, `savOpenMsg` 8005D7AC, `winTopMsgTask` 8006DC90; `cfgGetMsgSpeed` 8004F710 in `msgWinUpdate` 80069F74 when `msgWinWaitButton` is 1 | the same four calls, redirected to `cfgGetTextWaitMode` and `msgGetTextSpeed`; since stage 3 nothing reads the row |
| Text | msg* windows: events, talks (battle talks too, through `msgRunTalk`), chests, `msgBox`, save screen messages, the top message window; msgWin: field menu messages. Not battle messages (`cfgBattleMsgSpeed`), name entry (`namMsgCreate` opens with mode 0, always whole) or `msgOpenTest` (mode 10) | the same texts |
| msg* timing | NORMAL: mode 1; `msgParse` gives each character a delay of 1 and `msgDrawPageChars` counts down one delay a frame: 1 character a frame; wait code 0x801 waits (arg >> 1) + 1 frames. QUICK: mode 0, every line up to the next prompt in one frame, 0x801 waits nothing. Both: lines scroll away 3 px a frame (4 frames a line) | normal as NORMAL, fast as QUICK, instant as QUICK with the scroll done in one frame (`msgScrollText`) |
| msgWin timing | NORMAL: 2 characters a frame, a wait code c (0x801 and up) holds c - 0x7FF frames. QUICK: the whole text in one frame (`msgWinMode` 2 forces this at either value) | normal as NORMAL; fast and instant as QUICK |
| Skip | holding Cross shows a msg* page whole | the same, and holding Circle 10 frames runs through prompts (msg* only) |

So the row's two values equal normal and fast exactly; the setting adds instant, the hold skip and one value for all
saves. Decided: the row is synced. On open it shows the setting (normal NORMAL, fast and instant QUICK), a change
writes `play.text_speed` (NORMAL normal, QUICK fast) and the save byte gets the shown value; instant stays instant
until the row is changed. The setting keeps one value for every save; the save byte does not set it on load. Rejected:
the row grey with help pointing to the PLAY page, or the row saved but changing nothing.

#### Title letters
The title menu texts are sprites from a 4 bpp TIM (DATA.BIN sector 287, loaded by `ttlScreenCreate` with files
0x23-0x25): image at VRAM 576,0, 256x128 px, CLUT 16x4 at 0,502 (index 2 white, 3-14 a grey ramp for the edges, 15
transparent). `ttlTextInit` takes letter indices: letter i is the 10x10 cell at u = 10 * (i % 9), v = 10 * (i / 9),
drawn every 10 px. The cells: 0-8 A B C D E G H I L, 9-17 M N O P R S T U W, 18-20 X Y _. Missing for A-Z: F J K Q V Z
(also no digits or punctuation). The English patch's texture has the same set.

Cells 21-35 are blank in the TIM (transparent), and row 3 (cells 27-35, y 30-39) is blank from x 0 to 127, so it
starts on a VRAM word and needs no read back. The six letters are in cells 27-32 (F J K Q V Z), in the same style
(2 px strokes, white core, the CLUT's grey ramp on the edges): F is E without its bottom bar, K from H's stem and X's
arms, Q from O, V from Y and X, Z from E's bars and X's diagonal, J from U's right stem and bowl. They are a table of
CLUT index strings in `src/patch.c` (`titleLetters`), written to VRAM 576,30 (15x10 words) with `LoadImage` by the
`ttlScreenInitTexts` replacement before it builds the texts. Cells 21-26 and 33-35 stay free.
The entry is named CONFIG, the game's own heading for the screen: C O N F I G = 2 11 10 27 7 5.

#### Design

| Item | Design |
| --- | --- |
| Entry | The game's `cfgOpen` and `cfgProc` stay the screen: `cfgOpen` and `cfgProc` call redirects (`src/redirect.tsv`: `cfgLoad` to `cfgLoadPages`, `cfgReadPad` to `cfgReadPadPages`, the heading text, `cfgDraw` to `cfgDrawPages`, and both `tskKill` calls to `cfgKillPages`), so the CONFIG page is the game's code. A native task function is not used: debug builds' `a2cCheckFunc` aborts on one. On a port page `cfgReadPadPages` returns no button except 13 (EXIT) and 15 (Square) and sets the cursor row to 7. The system menu, the camp menu and the title all reach it |
| Pages | L1 and R1 switch pages (unused by the game): CONFIG (the game's 7 rows; hidden when opened from the title, as its values are in the save), GAMEPLAY (PRESET first, see "Presets"), DIFFICULTY, DISPLAY, RENDER, AUDIO, CONTROLS, KEYBOARD, GAMEPAD, LANGUAGE (title only, with S10). The heading box shows the page name with `L1` and `R1` marks at its ends |
| Layout | The game's: 16 px rows from y 32, label at x 27 in mode 2, values in the column from x 160, EXIT as the last row, help box below. A page with fewer than 7 rows draws the rest as empty row boxes, as the CONFIG page does. More than 7 rows scroll, with ▲▼ at the box edge (on the EXIT row's line) |
| choice | Left/right and Circle cycle with wrap, as the game. Values show side by side when there are at most 3 and each fits 18 / count characters (6 each for 3, 9 each for 2); otherwise one value as `< NAME >` (18 characters) |
| number | Left/right step (1 for scales, 5 for percents, 10 for the difficulty scales), held repeats with `padTestRepeat`; shown as `< 100% >`, `< X4 >` or, for the internal resolution, `< X4 1080P >` (the display it suits; its value help gives the size, 1280x960) |
| flag | ON OFF, the game's two-value row |
| device list | `audio.output_device`: DEFAULT then SDL's playback devices, read when the page opens, upper case, non-ASCII as `?`, cut to 18; stored by name, a missing name plays on the default and shows `(MISSING)` |
| binding | KEYBOARD and GAMEPAD pages, one row per pad button; Circle waits for the next key or gamepad button (the window thread captures it, Escape or 5 s cancels); a key already bound to another button is swapped |
| bug fixes | Two ON OFF rows on GAMEPLAY, BREAKING BUGS and OTHER BUGS (`play.fix_breaking_bugs`, `play.fix_behaviour_bugs`); no per-bug rows |
| Dependent rows | Rows that need another value (CRT rows, rumble strength, the custom scales, expert mode) draw grey (colour 1) and stay editable |
| Apply | Each change sets the value on the runtime's Config through the path the settings file watch uses (window, renderer `requestSettings`, `applyPlaySettings`), at once. The TOML is written when the screen closes, by EXIT or Square. Square (cancel) keeps the port changes, which were applied live; the CONFIG page keeps the game's save or cancel |
| Help | Labels and values are upper case ASCII in mode 2, as the game's rows. The help box shows the setting's help, then on a new line the focused value's help, in Japanese (large font, 22 x 4). The English path (ASCII mode 0, word wrapped, `MenuLanguage::en`) is built and tested, but `smtOpenOptions` always opens with `ja` until a language setting exists |
| Text per language | New table fields: `menuLabel` (upper case ASCII, at most 16), `menuValues` (upper case ASCII), `help` and `valueHelp` as `{en, ja}` pairs. `label` and `description` stay the TOML's. Japanese is UTF-8 in the source, encoded once at start through the verified glyph table; a test checks each string encodes and fits its box |
| MESSAGE SPEED | Synced with `play.text_speed` ("MESSAGE SPEED and text speed"): NORMAL and QUICK are normal and fast, instant shows as QUICK |
| Title | Two more rows, CONFIG and QUIT GAME, at y 98-194 (24 px apart, between the logo and the copyright line); `src/replace.tsv` replaces the title menu's functions (`ttlScreenMenu` and the ones it enters) with C in `src/patch.c`. Texts 4 and 5 (NORMAL, EXPERT) hold the two rows while the menu shows and are built again when the new game submenu opens or closes. CONFIG opens `cfgOpen` with the port pages only (`cfgOpenPortPages`), clears the pad state so the Circle that chose it does not step PRESET in the screen's first frame, and the title waits for its task; QUIT GAME opens the quit prompt |
| Defaults | Each port page has a DEFAULTS row above EXIT, and the first port page also an ALL DEFAULTS row after it, which resets every port page. Circle on it shows the question in the help box with YES NO in the value column (cursor on NO; left/right choose, Circle confirms, Cross answers NO); YES sets every row of the page (ALL DEFAULTS: of every page) to its default, applied live like an edit. The CONFIG page has none (its values are save data with the game's own cancel) |
| Checks | Driver item `options` (open from the system menu, press a pad sequence, log page, row, value). ctest: the CONFIG page against Redux pixel for pixel apart from the L1/R1 marks; a value changed in the menu equals the same value from the command line (result lines and a frame); every row's help fits; DEFAULTS restores a page; the title menu with CONFIG and the new letters |

Table text as built (`include/settings.h`): each row has `page` (`SettingPage`: GAMEPLAY, DIFFICULTY, DISPLAY,
RENDER, AUDIO, CONTROLS, KEYBOARD, GAMEPAD, ONLINE in L1/R1 order, names in `settingPageNames`), `step` and `format` (`plain`,
`percent`, `times`, `resolution`) for numbers (1 for the window and internal scale, 5 for percents, 10 for the difficulty scales),
`menuLabel`, `menuValues` (a flag's are OFF ON in value order) and `help` and `valueHelp` as `MenuText {en, ja}`.
`defaultsLabel`, `defaultsHelp`, `defaultsQuestion` and `defaultsValues` hold the DEFAULTS row's text. Japanese uses
full-width digits, letters and punctuation, since the large font has no ASCII. `tests/settings.cpp` checks that every
Japanese text encodes, that help plus each value's help fits 22 x 4 (Japanese) and 33 x 3 word wrapped (English, ASCII
mode 0), labels fit 16 characters and values 14 (`< NAME >` in 18). The binding rows share one help per page. `audio.output_device` is a text row (empty for DEFAULT); the audio
output opens the named device at start and after a device loss, the default when it is not connected; switching it
live and the device list are step 5's.

### Debug
| Key | Values |
|---|---|
| debug.console | false (default), true: Windows only, opens a console window with the log at start. The Windows exe is a GUI program, so no console shows otherwise; started from a terminal it prints the log there either way. Not on the options screen; applies at the next start |

### Online
The ONLINE page holds `online.auto_update` (default on) and `online.crash_reports` (default on). A public release
asks both on its first start (the ONLINE screen, before the disc check) and writes them; a file with
`online.crash_reports` counts as asked. Auto update checks the signed `release.json` of the latest GitHub release after
the window opens, downloads and stages a newer archive in `.update/` beside the exe, and installs it when the game
quits (the player can restart at once); replaced files go to `.update/old/` and are removed on the next start. Crash
reports: docs/errors.md, Sentry. The `update-restart` test checks a local folder instead (`--update-source=DIR`,
`--update-key=HEX`, test builds only) and presses Restart now during the opening movie.
