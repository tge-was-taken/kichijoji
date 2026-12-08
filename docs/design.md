# Kichijoji: design

Builds SMT1 (PlayStation 1, SLPS_031.70, retail) as a native x86-64 program: asm2c translations of the game,
its overlays and the PsyQ code that only computes, plus native replacements for the PsyQ code that drives hardware,
over SDL3 and SDL GPU. Game data are host symbols in one section below 4 GiB, and game pointers stay 32 bits wide
(clang `__ptr32 __uptr`, marked as in p2), so data layouts hold. Nothing is emulated: no CPU interpreter, no register-level GPU, SPU, CD or DMA model.

Numbers come from the IDB (`smt1 combined.i64`, 3958 functions) and driver runs in PCSX-Redux. "Per frame" is per
GameLoop iteration (one `padUpdate`).

## 1. Components and composition root

| Component | Lang | Does |
|---|---|---|
| game | C, generated, marked | asm2c output: the EXE, the 8 overlays, libgs, libgte, libsnd, the packet builders of libgpu, libc but `printf` |
| data | C, generated, marked | One block per IDB segment in `smt_data` with its pointer words ([Pointer model and memory](#3-pointer-model-and-memory)) |
| memory | C++ | The game data section: bounds checks for native code, scratchpad, heap and stack, packet links ([Pointer model and memory](#3-pointer-model-and-memory)) |
| vblank | C++ | The vblank clock, the interrupt mask, handler slots ([Threading](#4-threading)) |
| gpu, platform, display | C++ | SDL GPU device; window, events and present; the frame to show |
| renderer | C++ | libgpu's hardware entry points: OT walk, primitives, VRAM transfers on the GPU ([GPU: renderer, VRAM and StoreImage](#6-gpu-renderer-vram-and-storeimage)) |
| gte | C++ | GTE registers and commands as integer math ([GTE unit](#21-gte-unit)); translated `cop2` instructions and the libgte natives call it |
| spu | C++ | libspu natives over the spu service: SPU RAM, 24 voices, noise, reverb ([SPU service](#22-spu-service)) |
| audio | C++ | Mixes the spu service once per vblank into an SDL audio stream or a WAV dump; paces windowed vblanks ([SPU service](#22-spu-service)) |
| cd | C++ | libds and libcd over the disc image, reads timed in vblanks |
| pad, card | C++ | libpad from SDL gamepad and keyboard; libmcrd and libcard over `.mcd` files |
| movie | C++ | `movPlay` and the movie functions it reaches: STR split, MDEC and XA decode, present, CD audio ([Movies](#23-movies)) |
| bios | C++ | libapi, libetc and the BIOS calls the game reaches; `setjmp`, `longjmp`, `printf` |

- Components are plain structs holding references to what they use. No base classes, no virtuals.
- Root `main.cpp`: `Config` (argv, read once), then one `Runtime` holding the interrupt mask, `Memory`, `Vblank`,
  `Display`, `Gpu` and later the other components. It starts the game thread and runs the SDL loop (events,
  present) on the process main thread. Headless runs skip the window.
- Replay root `replay.cpp`: `Config`, `Memory`, the vectors, the runner.
- `replace.tsv` is the one list of replaced functions: name, address, level, kind (native, patch, drop), reason.
  asm2c reads it and calls the replacement instead of translating the function. `redirect.tsv` lists single call
  sites that call another function instead of the callee ([asm2c and the replay](#8-asm2c-and-the-replay)).

## 2. Replacement levels

Rule (as p2): per subsystem, take the highest boundary at which the replacement is a host call or a short body
with the documented effect. A boundary is out when the code below it needs a device modelled. Code under a
replaced function is not translated; if something still reaches it, its stub aborts with the name and caller.

The PsyQ block is 8006DEAC-8009E6C8; overlays contain no library code. Only library and BIOS code touches io
registers (`hardware.tsv`); game code touches only RAM and the scratchpad. Game code has no `cop2` instruction:
the GTE is used only inside libgte (26 functions, 222 `cop2`) and libgs (57 functions, 406 `cop2`).

| Library | Functions / called from game / game sites | Calls per frame (field_dungeon / battle) | Level | Replacement |
|---|---|---|---|---|
| game, overlays | 3958 in the IDB, 8 overlays | n/a | none | asm2c |
| libgpu packet builders (`SetPoly*`, `SetSprt`, `SetLineF2`, `AddPrim`, `ClearOTag(R)`, `GetTPage`, `GetClut`, `SetDrawMode2`, `SetDrawMove`, `SetDrawEnv`) | of 95 / 41 / 215 | 193 / 378 (`AddPrim` 82 / 235; field_map 654) | none | asm2c: they only write memory |
| libgpu hardware entries (`DrawOTag`, `DrawSync`, `LoadImage(2)`, `StoreImage(2)`, `MoveImage(2)`, `ClearImage`, `PutDrawEnv`, `PutDispEnv`, `SetDispMask`, `ResetGraph`, `SetVideoMode`, `DrawSyncCallback`, `GetDrawEnv`, `GetDispEnv`) | | `DrawOTag` 3, `ClearImage` 1, `DrawSync` 1 | libgpu | renderer ([GPU: renderer, VRAM and StoreImage](#6-gpu-renderer-vram-and-storeimage)). Game code writes primitive packets itself (setcode sites 0x28, 0x2C, 0x38, 0x40, 0x64, 0x74, 0x7C), so the packet is the interface; `DrawOTag` walks the OT and draws them |
| libgpu debug font (`FntOpen`, `FntPrint`) | | 1-4 (`FntFlush` never called) | libgpu | `FntPrint` formats to the log in debug builds, otherwise nothing |
| libgs | 144 / 24 / 53 | 208 / 195 (`GsSortObject4J` 27 / 25 objects) | none | asm2c; `cop2` calls the gte unit ([GTE unit](#21-gte-unit)). `GsInitGraph`, `GsSwapDispBuff`, `GsDefDispBuff` reach libgpu's entries, which are native |
| libgte | 34 / 7 / 13 (+ `RotMatrixX`, `RotMatrixZ`, `ScaleMatrix`) | 175 / 163 | libgte | 20 exact natives (the functions with vectors), the rest asm2c over the gte unit ([GTE unit](#21-gte-unit)). Exact integer GTE semantics (flags, saturation, UNR division), checked by vectors that record GTE registers |
| libetc | 29 / 3 / 15 | ~99 (`VSync` 35, of which libgpu's `get_alarm` 25) | libetc | vblank service: `VSync`, `VSyncCallback(s)`, `ResetCallback` ([VSync semantics](#5-vsync-semantics)) |
| libapi | 45 / 4 / 5 | ~8 | BIOS | `Enter/ExitCriticalSection` take and release the interrupt mask ([Threading](#4-threading)), `FlushCache` nothing, `StartRCnt` records, `InitHeap` native heap |
| libc | 21 / 12 / 324 (`bzero` 140, `sprintf` 123 sites) | 7-26 | none | asm2c: `mem*`, `str*`, `bzero`, `sprintf` and `rand` are plain code on game memory (`sprintf` takes its o32 varargs from the game stack as on the PS1). `printf`, `puts`, `putchar` go to the log; `setjmp` and `longjmp` are native |
| libsnd | 135 / 33 / 50 | 19-26 (`SsSeqCalledTbyT` once per vblank) | none | asm2c. Tick mode `SS_NOTICK` (`SsSetTickMode(0x1000)`), so `SsStart` installs no interrupt; `sysVSyncCallback` ticks the sequencer. `_SsInit` is the only libsnd function that writes io registers: its patch row hands `_SsInit_tbl` to `spuSetCommonWords` |
| libspu | 51 / 2 / 3 | 70 (`SpuGetVoiceEnvelope` 48, `SpuSetKey` 4) | libspu | spu service ([SPU service](#22-spu-service)): SPU RAM 512 KiB, ADPCM, ADSR, pitch, noise, reverb, CD volume |
| libds, libcd | 89 / 13 / 18; 34 / 9 / 10 | 6-10 | libds | cd service over the disc image ([Threading](#4-threading)). |
| libpress, `St*` | 19 / 6 / 8 | boot FMV only (`StGetNext` 255k polls per frame count, `DecDCTout` 233) | game | movie: `movPlay` native. Its loops poll `StGetNext` and `DsControl`, and its DCT callback shares state with the main thread; all of it goes |
| libpad | 46 / 4 / 7 | 192 (interrupt-side SIO; `chkRC2wait` 80 busy waits on root counter 2) | libpad | pad service: SDL input written into the buffers given to `PadInitDirect` at each vblank; a press shows for two vblanks at least, so a tap shorter than a frame reaches the game |
| libmcrd, libcard | 38 / 11 / 14; 20 / 1 / 1 | 4 | libmcrd | card service over 128 KiB raw `.mcd` files (the format emulators use) |
| BIOS stubs | 314 names + ~34 A0/B0/C0 stubs | n/a | BIOS | Native where reached, abort stub otherwise |

English patch: a blob in DATA.BIN entry 10 is copied to 0x801281B8, decrypted, and patches `j`/`jal` words at run
time. The port targets retail first; for the patch, asm2c translates the blob and the patches are applied to the
translation statically (stage S10).

### 2.1 GTE unit

| Item | Rule |
|---|---|
| Registers | `smt::Gte` (`include/gte.h`, `src/gte.cpp` in `core`): 64 raw `u32` words, data 0-31 and control 32-63, the layout of Redux's CP2D/CP2C that the vectors record. One register file per process (`getGte()`, a function static): the game thread's, or the replay child's |
| Transfers | MFC2 and SWC2 write the extension back as the hardware does (1, 3, 5, 8-11 signed; 7, 16-19 unsigned), 15 reads SXY2, 28 and 29 pack IR1-3. MTC2 and LWC2: 15 pushes the SXY FIFO, 28 sets IR1-3, 30 sets LZCR, 31 is read only. CTC2 sign-extends 4, 12, 20, 26, 27, 29, 30; FLAG keeps bits 12-30 and sums bit 31 |
| Commands | All 22 (RTPS, RTPT, NCLIP, OP, DPCS, INTPL, MVMVA, NCDS, NCDT, CDP, NCCS, NCCT, CC, NCS, NCT, SQR, DCPL, DPCT, AVSZ3, AVSZ4, GPF, GPL) as integer math: 44-bit MAC wrapped per addition with sticky overflow flags, IR, color, SZ and SXY saturation, the UNR division, RTPS's IR3 rule, MVMVA's far color quirk (cv 2) and garbage matrix (mx 3). Any other code aborts |
| Reference | PCSX-Redux `src/core/gte-internal.h`, `gte-instructions.cc`, `gte-transfer.cc`, the emulator that recorded the vectors; ctest `gte` (`tests/gte.cpp`, 21 cases) |
| Write to use | A GTE write reaches a command only 0-2 instructions later, by command and register (Redux `gte-write-to-use.h`, from hardware tests). asm2c applies it statically: a write 1 or 2 instructions before a command in the same block that reads the register later is held in a local and written after the command, so the command sees the old value. 4 sites, all libgs (`GsTMDfastG4L`, `GsTMDfastG4LFG`, `GsTMDfastTG4L`, `GsTMDfastTG4LFG`): the fourth normal's VXY0 is loaded right before NCCT or NCDT, which lights with the previous one |
| Screen table | `render.geometry_precision` subpixel (docs/settings.md): RTPS and RTPT also keep each SXY point before its rounding (X, Y from the unshifted MAC sums, H / Z undivided, kept only when its whole pixel is SXY's) in a FIFO beside SXY0-2 (`Gte::screenPoints`). SWC2 of SXY0-2 or SXYP in translated code is `smtGteStore(address, reg)` (asm2c), and `RotTransPers4` stores the same way: the word goes to memory and its point into `ScreenTable`, 65536 entries direct mapped by the game address, with the renderer's frame count. The renderer takes a point only for the same address and word, stored this frame or the last. Off (the default), the table is empty and nothing else changes: the game and the replay see the same registers and memory |
| Level | 20 libgte functions with vectors are exact natives in `src/gte.cpp` (`_InitGeom`, `SetRotMatrix`, `SetTransMatrix`, `SetLightMatrix`, `SetColorMatrix`, `SetGeomOffset`, `SetGeomScreen`, `ReadGeomScreen`, `SetFarColor`, `SetBackColor`, `SetDQA`, `SetDQB`, `PushMatrix`, `PopMatrix`, `MulMatrix`, `MulMatrix2`, `ApplyMatrixLV`, `RotTransPers4`, `SquareRoot0`, `RotMatrix_gte`): transcribed from the IDB disassembly with the same register traffic, since the GTE registers are outputs too. The other `cop2` code stays translated over the register model: libgs (`GsTMDfast*`, `GsGetLw`, `GsMulCoord*`, `GsSetLightMatrix`, `GsSortSprite`, ...) and the libgte functions without vectors (`RotTransPers`, `RotTransSV`, `RotAverage*`, `NormalColor*`, `ReadSZfifo*`, `RotMatrixZYX_gte`), where a native would be unchecked |
| Replay | `replace.tsv` kind `exact`: asm2c writes no replay copy of the translation (table flags 2 and 32), the replay runs the native body against the vectors and counts it as its own group. Measured (release, 41201 judged vectors): 38830 pass, 298 only through the address map, 949 of 1039 functions pass all; the exact natives are 1131 of 1167 vectors and 16 of 19 functions. Of the 2863 former GTE vectors, 173 v0 failures were wrong IDB prototypes (`dngSetCoordRot`, `dngDrawBanner`, `dngLoadLocalMap`, `dngSetAmbient`, `dngUpdateSway`: void now, no caller reads v0); `dngInitProc`'s 8 (a halfword copied as one word that looks like an address) and `dngMainProc`'s 1 (a `_SsFCALL` function pointer) remain, open question 6 |

### 2.2 SPU service

| Item | Rule |
|---|---|
| Level | libsnd stays translated and reaches the SPU only through libspu: `SpuSetVoiceAttr` (`SsUtAllKeyOff`, `_SsVmFlush`, `_SsVmInit`), `SpuSetKey`, `SpuGetVoiceEnvelope`, `Spu{Get,Set}{Reverb,Noise}Voice` (all from `_SsVmFlush`), `SpuSetNoiseClock`, `SpuSetCommonAttr`, `SpuSetReverb`, `SpuSetReverbModeParam`, `SpuClearReverbWorkArea`, `SpuInit`, the allocator and the transfers; `movPlay` uses the CD volume. No `_spu_*` global is read outside libspu, so all libspu state lives in `smt::Spu` |
| Natives | `src/spu.cpp` transcribes each libspu function from the IDB and stores what it would write to the SPU registers in `Spu` fields by name (volume words, pitch, start and repeat addresses, ADSR words, control bits, the 32 reverb words); there is no register file or address decode. libspu's own globals (reverb mode, delay, feedback, on flag, work area offset, each voice's sample note) are `Spu` fields too. libspu's tables (`_spu_rev_startaddr`, `SpuSetReverbModeParam_tbl`, `_spu_note_pitch`, `_spu_fine_pitch`, `_spu_init_block`) are read from game data. Every native holds `Spu::mutex`; natives reach the service through `getSpu()` so the spu test runs them on its own `Spu` |
| Core | `include/spu.h`, `src/spu.cpp` in `core`, after PCSX-Redux `src/spu` and psx-spx: ADPCM blocks (filters 0-4, shifts 13-15 act as 9, `(sum + 32) >> 6`), loop start, repeat and end flags; 4-tap Gaussian interpolation (Redux `gauss.h`) on a 16.16 pitch counter capped at 0x4000, key on fills the 4-sample window; ADSR with Redux's rate tables and step phase, the exponential knee at 0x6000, decay to sustain by `(env >> 11) & 0xF <= SL`, release to 0 ends the voice, an end block without repeat silences it; volume sweeps; noise LFSR; reverb at 22050 Hz per side with the 39-tap half-band filter (Redux `reverb.cc`); main volume and clamp. Not modelled: Redux's 4-sample key-on delay, FM, CD and external input samples, SPU IRQ |
| Timing | 44100 Hz; the samples before vblank n are `n * 44100 * 6825 * 263 / (2 * 53693175)`, 737.11 per vblank ([Threading](#4-threading), Vblank pacing). The audio component's vblank handler, added before every other, mixes the period that ends at that vblank, so the sequencer's key-ons in slot 4 (`SsSeqCalledTbyT`, `SS_NOTICK`) start the next period, and a libspu call between vblanks takes effect at the next vblank. The mix is the same headless and windowed. Headless always mixes: libsnd frees voices by `SpuGetVoiceEnvelope` |
| Output | `Audio` (`include/audio.h`, `src/audio.cpp`, library `audio`): `AudioMode::silent` (headless) discards the samples; `AudioMode::device` (window) opens the default playback device with `SDL_OpenAudioDeviceStream` (s16 stereo, 44100 Hz) paused, `start()` queues 2 vblanks of silence and resumes it after `vblank.start()`. The vblank handler puts each period on the stream. `--dump-audio=FILE` (`Config::dumpAudio`) writes every period to a WAV file in both modes |
| Pacing | `VblankPacing::audio` in windowed runs: the stream's get callback releases vblanks (`Vblank::allowVblank`, an atomic counter with `notify_all`) until the queued samples plus the released vblanks not yet mixed cover the request and 2 vblanks more. The vblank thread waits with `std::atomic::wait` and runs one vblank per allowance, late ones in a row, so the sequencer loses no tick; `Audio::underruns` counts requests that found the stream short. Measured under WSLg: 10 minutes, 0 dropped, 2 underruns at vblank 4 (boot runs no vblank before its first wait) |
| Checks | ctest `spu` (19 cases: ADPCM blocks against samples by the no$psx formula, pitch steps and cap, end and repeat flags, ADSR attack, decay, frozen sustain, linear and exponential release, slow rates, volume sweeps, Gaussian output level, reverb silence and echo, `getNotePitch` against `_spu_note2pitch`, the natives `SpuSetVoiceAttr`, `SpuSetKey`, `SpuGetVoiceEnvelope`, `SpuSetCommonAttr`, CD volume, `SpuSetReverbModeParam`, voice bits, noise clock), `audio` (period lengths, WAV dump), `vblank` (audio pacing), `title-audio` (below) |
| Title BGM | `kichijoji --headless --frames=1500 --dump-audio` against Redux's `-wavdump` of the boot. `tools/audiodiff.cs compare` aligns the BGM onsets after the movies and compares 10 s; ctest `title-audio` fails above 14% RMS error. The remaining error is where in a vblank Redux's CPU reaches each key-on, which the port does not model (no hardware timing), plus key-ons shifted by one sample because `getVblankSampleTime` floors `v * 737.13` |

### 2.3 Movies

The boot plays three movies: the first boot movie (`movPlay` end frame 218), OP01.STR (285) and OP02_A.STR (830), all 24-bit with flags 1
(START skips). `movPlay` is native; it and the decoders are in `src/movie.cpp` (`include/movie.h`).

| Item | Rule |
|---|---|
| Disc | `build disc` extracts the 7 STR files as 2336-byte mode 2 sectors (the raw sector without sync and header; manifest column `sector`). `Cd::readModeTwoFile` reads one whole; `Cd::read` aborts on a movie |
| Split | `splitMovie`: video sectors carry the 0x8001 STR header (frame number, sector index and count, bitstream size, width, height); audio sectors have the submode audio bit. The first boot movie: 2288 sectors, 223 frames of 9 or 10 sectors, an XA sector every 16, 320x240, BS v2; OP01: 289 frames, XA every 8 |
| Video | `decodeBitstream` (BS v1-3, the libpress VLC code book, as Redux `supportpsx/dct.cc`), then `decodeFrame` (Redux `core/mdec-decoder.cc`'s AAN path with the standard quant and scale tables, macroblocks in columns of 16 pixels, 24-bit rows or 15-bit pixels with the mask bit). The frame goes to the buffer rectangle by `Renderer::loadImage`; the display shader reads 24-bit mode ([GPU: renderer, VRAM and StoreImage](#6-gpu-renderer-vram-and-storeimage)) |
| Audio | `XaDecoder` (Redux `core/decode_xa.cc`: 4 and 8-bit, mono and stereo, 37800 and 18900 Hz) and `XaResampler` (Redux `spu/xa.cc`: 18900 Hz doubled, 37800 to 44100 Hz by the 7-phase zigzag filter, unity CD attenuation). The 44100 Hz frames go to `Spu::cdInput`; the mix adds them at the CD volume, to the reverb input when control bit 2 is set |
| Pacing | The movie is output, so it is paced by its own rate on the audio clock, with no CD model. The stream rate is derived from the XA interleave: XA rate times sectors between audio sectors over the stereo frames one audio sector holds (`MovieStream::rateNumerator / rateDenominator`; first movie 18900 * 16 / 2016, OP01 37800 * 8 / 2016, so 150 sectors per second in all 7 files). That is the stream's own arithmetic: the audio plays as fast as the stream arrives, and 150 is the double-speed rate it was authored for, not a modelled drive. The position is `getVblankSampleTime(vblanks since start)` (the spu's output clock, which paces windowed vblanks, [SPU service](#22-spu-service)) at that rate. An audio sector goes to the spu when the position passes it; frame k is decoded at once and shown (`PutDispEnv`, `SetDispMask(1)`, `DrawSync`) at the first `VSync(0)` after the position passes frame k+1's last sector, where the original decodes the next frame. 15 fps, 4 vblanks per frame. The `VSync` waits and the CD volume and clear steps are `movPlay`'s, `movOpen`'s and `movClose`'s |
| End | The next frame number reaches the end frame (that frame is decoded, not shown, as the original), START with flags bit 0 (returns 1), START and SELECT with bit 5 (returns 2). Then the CD volume goes to 0, the screen is cleared, the saved DISPENV and CD volume come back and `Spu::cdInput` is emptied |
| Decoder choice | Native, CPU. FFmpeg's decoders are not Redux's; the native ones are Redux's and match it exactly. Measured in release: bitstream 0.11-0.28 ms plus IDCT and colour 0.69-0.92 ms per 320x240 frame (median total 0.63-0.74 ms over OP01, the first movie and OP02_A); in the boot 1.0 ms decode and 1.05 ms `loadImage` + `DrawSync` per frame against a 66.7 ms frame period. Moving IDCT and colour to SDL GPU could save at most 0.75 ms per frame, and the upload is paid either way |
| Checks | ctest `movie`: a macroblock (first boot movie frame 60, macroblock 1) decodes to Redux's 16x16 pixels; that frame decodes to Redux's run lengths and pixels (hashes); an XA sound group and a whole sector decode to Redux's samples; the stream rate; the resampler's 6-in 7-out and doubling. Outside ctest: all frames of the first boot movie and OP01 and XA sectors equal Redux's decoders byte for byte (`~/.local/state/smt-decomp-work/data/port/movies/ref`) |
| Against Redux | `--dump-movie=N` writes VRAM every Nth presented frame; Redux smt-trace `-vram-site 8004635c -vram-site-every 10` writes VRAM at `movPlay`'s `PutDispEnv` call (`movies/compare.txt`). 49 sampled presents over the first movie and OP01: the same STR frame is identical on both sides; both present every 4 vblanks; from each side's audio onset the port shows a frame 1.6 vblanks (27 ms) after Redux in the first movie and 1.9-3.9 (32-65 ms) in OP01. Redux's count at that call is 1 lower in the first movie and 2 lower in OP01 (frames shown elsewhere, not resolved). Audio: aligned windows of 0.25 s correlate 1.0000 and differ by at most 1 LSB; Redux's XA output slips 106 samples over the first movie (gaps), OP01 holds 103-106. Redux starts the first movie 12.53 s later (BIOS, loads) and OP01 0.96 s later still (CD seeks the port does not time) |

### 2.4 Driver scripts

`kichijoji --script=FILE` runs a driver script with the same C that PCSX-Redux runs (`driver/`, script language in
`driver/README.md`), so one script runs on both and each writes `result.txt` with the same lines.

| Item | Rule |
|---|---|
| Builds | Redux: `driver/redux` (Makefile) links `driver.c` and `driver_io.c` with `redux.c` (PCdrv files, interrupt mask, trace tags, exit port) and `hooks.S` (jal patches) into a MIPS ELF loaded beside the retail game. The port: CMake target `game-driver`, marked C inside game.o; `include/smt1_addrs.h` gives the `ADDR_` names as host addresses of the IDB names, `src/driver_file.c` maps the driver's file and exit calls to natives in `src/driver.cpp` |
| Hooks | At the sites Redux patches: `GameLoop` (`src/patch.c`) calls `driver_pad_update` and `driver_vblank(2)` in place of `padUpdate` and `VSync(2)` (the driver counts the frame, runs the script and skips the wait under `pace off`), `OnOverlayLoaded` calls `driver_overlay_loaded`, `evtCmdIfRand` takes its roll from `driver_event_rand`, `movPlay` (`src/movie.cpp`) reads `driver_movie_pads`, `lvupAllocProc`'s `padTestRepeat` down test calls `lvupTestDown` (`redirect.tsv`), which asks `driver_lvup_down`. `BtTalkRun`'s talk script start and `D1EncEnmGet`'s roll call `evtStartDriverTalk` and `D1EncGetDriverRand` (`redirect.tsv`), which ask `driver_talk_start` and `driver_encount_rand`. Without `--script` the game calls the originals. `link-game` keeps the `driver_*` symbols global |
| Files | `script.txt` is the `--script` file, `result.txt` goes to the working directory. The run ends when the script exits |
| Addresses | `drvIsGameAddress` (Redux: KSEG0 RAM; the port: game memory) guards task pointers the driver follows: the battle mode's task word holds 3 while it starts |
| Frames | Redux frame R is port frame R + offset, constant within a phase: CD reads take no frames in the port. Title menu -79, DREAM 1 (new game) -116, field map -135, dungeon -142, event -152, battle -167 (from the encounter). The title's animation and blink follow vsyncs, so its VRAM matches Redux's only at measured pairs (offsets -90 and -98) |
| Encounters | The idle task (`tskInitSystem(sysStepRandom)`) steps `rand` once per frame, so Redux's extra frames give another `rand` state at the dungeon: the battle script meets Gaki in the port (port frame 145) and Jack Lantern in Redux (312). The battle's pixels differ in the enemy's picture and name only. The check skips the enemy (picture and name in both display buffers, its texture at 896,16 and CLUT row 482) and wants 0 pixels elsewhere. Seed alignment was rejected: the extra frames fall in CD reads spread over boot, map load and battle load, so no single wait or `rand` write in the port reproduces Redux's state without a number re-measured whenever load frame counts change (a `wait 167` before `location` meets another enemy), and the enemy picture is a CLUT sprite already covered by the title and renderer tests |
| Event sweep | The `event` item starts one procedure out of context, so it first loads the overlay the procedure's commands call into without loading it: `drvEventOverlays` in `catalog_tables.h` (`sweep header`: the first such command on the procedure's paths unless an op 74 comes first), else the battle overlay, through the game's `evtCmdLoadOverlay`. It runs at the procedure's location, `drvEventLocations` in `catalog_tables.h` (`sweep entries`: the map event that starts the procedure, else the nearest referrer's), and joins the hero when the party is empty, as in play. A procedure in `driver/scripts/sweeps/event_callers.tsv` needs the state its caller sets up (a battle, picture slots, an enemy): the item starts the nearest procedure the field starts (map event) with a path to it, as play does, else the first procedure of its referrer chain (a jump, branch, call (2F) or fall-through into it) that needs none or one that calls it from another file (op 62), from `drvEventCallers`. The path (the boss sweep's solver: event bits, window answers, rolls, hero alignment, partners) is set up as for a boss, plus what its checks need: the hero level of a level check (`code_t_06lvhk`), the enemy demons of COMP stock checks (`code_t_08nakc`, up to 3) and a demon for the living demon check (`code_t_6bgaai`) created in the stock, the item of an item check (op 4E) added as a treasure does. A row with a target pc leads the path to that command (5:3's Waruo fusion, 13:45's Seraphim fusion) and the item runs until the event passes it. A path with battles gets the boss party and a hero at level 99 with base stats 40 (a new game's hero has 18 HP and dies in the first round; at level 70 with stats 20 the Chaos Hero kills him); it wins its fights with circle, and in the battle it falls through (op 55: a round that ends with both sides standing hands back to the event, `BtUpdateReturn` sets return 4 and the event goes on with the next command) every member defends. A name entry on the path (`namProc`) gets a one-letter name: circle, START (the cursor to the end button), circle. The boss sweep keeps the new game's level 1 hero, so its results stay comparable with the earlier boss runs. The script runs several commands a frame, so the driver checks the pc at every command (`driver_event_cmd` replaces `evtRunScript`'s `evtExecCmd` call; the port redirects that call in `src/redirect.tsv`): a procedure the event only passes through (a branch) counts. The budget counts from when the event pc enters the procedure (result field `reached`, -1 when it never does within 12000 frames). `driver sweep` leaves out the ids in `driver/scripts/sweeps/event_skip.tsv` with their reason. The battle talk files 32-40 run only from `BtTalkRun` in a random encounter (mode 999, `evtTalkCmdTable`), so they are the talk sweep's: the `talk FILE PROC` item walks into an encounter at a dungeon location whose encounter row holds a demon with the talk code a talk from 40:0 reaching the procedure has (`sweep talks`, `drvTalks` in `catalog_tables.h`; `driver_encount_rand` gives the row entry), raises the hero to that talk's level (one level-up point per level over the stats), picks TALK, and `driver_talk_start` (in place of `BtTalkRun`'s `evtStartScript(work, 40, 0, 999, 0)`) sets the talk code and type and starts the procedure. The port redirects both calls (`src/redirect.tsv`) |
| Checks | ctest `phase-title`, `phase-newgame`, `phase-fieldmap`, `phase-dungeon`, `phase-event` and `phase-battle` (`tests/phase.cmake`): the script's result line with its entry frame, then VRAM at 2-4 port frames against Redux's `vram-site-R.bin` (`SMT_PHASES`): 0 pixels for each, the battle outside the enemy's rectangles (`framediff` SKIP). The battle ends at port frame 744 with bstate 16. Each runs about 3.5 s in release. `save-load` runs the save and load items |

## 3. Pointer model and memory

The IDB names every location game code reads or writes, so asm2c emits each address as a host symbol plus an
offset, and the data image as definitions whose pointer words are symbol references. There is no address map: no
fixed host address and no fold of the PS1 segments. Game code and data are C compiled as marked units, in which every
pointer is clang's `__ptr32 __uptr` (32 bits, zero-extended to an address), as in p2. Pointers hold host addresses,
so game data and translated functions are linked below 4 GiB. Survey data: `ptr_*.txt` and `disc_pointers.tsv` in the
work data directory.

| Item | Choice |
|---|---|
| Target | x86-64, clang 23. Linux first, Windows x86-64 (llvm-mingw) next; other targets in [Platforms](#37-platforms) |
| Pointer width | 32 bits ([Pointer width](#31-pointer-width)): `__ptr32 __uptr` in marked C. Registers in translated code are `u32`; native code holds a game pointer as `GameAddr` (`u32`) |
| Marking | p2's pipeline, copied: the compiler launcher `ptr32cc` (`tools/ptr32cc.cs`) preprocesses each marked unit, `ptr32_mark` (`tools/ptr32/ptr32_mark.cpp`) rewrites every pointer declarator outside system headers to `__ptr32 __uptr`, and clang compiles the result with the `ptr32-lower` pass plugin (`tools/ptr32/Ptr32Lower.cpp`). The pass makes the IR selectable, lowers static initializers, and checks every narrowing of a host pointer inline: a host address at or above 4 GiB stored in a 32-bit pointer calls `smtPtr32Narrow`, which aborts naming the site. `cmake/ptr32tools.cmake` builds the marker and the pass at configure from llvm-23-dev; `add_game_objects` sets the launcher on a target. `tools/ptr32/pointer_results.txt` lists the function pointer types whose 32-bit pointer result the marker accepts at an indirect call (empty; asm2c's calls return `u64`) |
| Marked | asm2c output (game, overlays, translated libraries), the generated data blocks, the IDB struct headers, the layout test, patch units written in C. C11 with `-fms-extensions` (added by the launcher), `-fwrapv -fno-strict-aliasing -fno-builtin -nostdinc`, UBSan alignment off (data keeps its MIPS alignment; the pass caps access alignment) |
| Native | Everything else, C++. Native units never include game headers; they reach game memory as `GameAddr` through `Memory::getPointer`. They call game code through marked entry functions that take and return integers only, so no pointer crosses between the two widths (p2's rule). A host pointer that marked code must hold is declared `SMT_PTR64` (`__ptr64`) |
| Placement | `-fno-pie`, `-no-pie -Wl,--image-base=0x50000000` (as p2): the executable, its data and the translated functions lie below 4 GiB and below ASan's shadow at 0x7fff8000. Pointer words in data are 32-bit absolute relocations (`R_X86_64_32`), so the link fails if a target ends up higher; at run time the narrowing check catches a host address (stack, `malloc`, SDL) that reaches a game pointer |
| Game data section | `smt_data`: the EXE's data, each overlay's data, the overlay load buffer, the scratchpad, the heap and the main stack, about 3 MiB. Under 16 MiB, so a 24-bit packet link picks one address in it ([GPU packet links](#34-gpu-packet-links)). `Memory` checks both limits at startup |
| Data definitions | Generated marked C, one block per IDB segment: a struct of byte arrays and pointer members in the PS1 layout, defined in `smt_data` with an initializer. A pointer word is a member initialized with `&sym` or `(u8 *)&sym + off`. Clang emits that initializer as an `addrspacecast` constant, which the backend rejects (measured: "unsupported expression in static initializer", in C and C++); `ptr32-lower` rewrites it to `ptrtoint` to `i32`, which the assembler emits as a 32-bit absolute relocation. This is p2's answer (its pass does it for the game's C data); measured: `R_X86_64_32 block+0xc` and `R_X86_64_32 visit` in `smt_data`. Each IDB name is a global label set to the block plus its offset by a top-level `.set` in the same unit. `tests/ptr32_game.c` holds such a block. Built by `tools/data.cs` ([Data writer](#38-data-writer)) |
| Layout | Each block keeps its PS1 layout. Measured: 878 accesses in game and overlay code (744 and 134) through 84 base addresses reach a named item other than the one at the base, for example `pty_ptr` (0x8010BED0) with `pty_money` and 90 other fields named as separate items. None crosses a segment. So items of one segment cannot be separate definitions, while segments can |
| Memory access | `lw t0, 8(a0)` becomes `*(u32 *)((u8 *)(uptr)a0 + 8)` in marked C, a 32-bit pointer plus the displacement. Measured (clang-23 -O2): `movl %edi, %ecx` once per incoming register, then `movl 0x8(,%rcx), %eax` per access. p2's form `*(T *)(uptr)(u32)(a0 + 8)` adds the displacement in 32 bits first and costs one `leal`/`addl` per access. The 64-bit add is exact because no address in `smt_data` plus a 16-bit displacement crosses 4 GiB |
| Code pointers | A function pointer word holds the host address of the translated function, or of a native replacement's adapter; all have the one signature ([asm2c and the replay](#8-asm2c-and-the-replay)) and `jalr` calls through a 32-bit function pointer, which the pass casts to address space 0. Jump-table words keep their PS1 values: translated code switches on the index and never reads them (as p2) |
| Native code | Takes and returns `GameAddr`. `Memory::getPointer(addr, size)` checks the range lies in `smt_data`; `Memory::getAddress(p)` gives the game address of a host object in it. No host allocation (malloc, SDL) reaches game memory |
| Sanitizers | ASan and TSan skip accesses outside address space 0, so a plain `__ptr32` access is not checked (p2 measured: no `__asan_*`/`__tsan_*` call). p2's fix, copied: the pass's last step (`Ptr32Widen`) casts the address of every load, store and atomic to address space 0 (a zero extension) at optimizer-last, before clang's sanitizer passes; release code is unchanged. Tests: `ptr32-asan` (debug) reads past a global through a marked access and expects `global-buffer-overflow`; `ptr32-tsan` writes one word from two threads through marked stores and expects `data race`; `ptr32-narrow` expects the narrowing abort. Generated data has no redzones (ASan does not instrument globals in a section named like a C identifier), so ASan does not see an overrun that stays inside `smt_data` |

### 3.1 Pointer width

| | 32-bit (`__ptr32`, chosen) | 64-bit host pointers |
|---|---|---|
| Translated accesses | Unchanged: 29845 game, 15313 library and 15679 overlay loads and stores keep their displacements | 91 struct types have 279 pointer members; widening them moves every later member and every array stride. asm2c sees only base register plus displacement, with no type per base register, so each access to those types would need a type proof |
| Pointer loads | 1795 game, 765 library, 719 overlay `lw` used as an address within 10 instructions; 135 called | Each becomes a 64-bit load, and each `sw` of a pointer a 64-bit store, found by the same type proof |
| Data images | Unchanged layout; pointer words are 32-bit relocations: EXE 1778 + 231 data and 434 + 55 function pointers, overlays 179 + 12 and 80 + 6 (`ptr_data.txt`, the second figure IDB-marked) | Every block's layout changes, which breaks the 878 cross-item accesses above |
| Loaded records | `GsMapModelingData` and `fileProcessSoundBank` write 32-bit pointers into loaded files ([Loaded records with pointer fields](#33-loaded-records-with-pointer-fields)): unchanged | No room for 8 bytes in a 28-byte TMD object or a 4-byte table entry: side tables and patches |
| Code cost | One zero extension per incoming base register (measured above) | None |
| Constraint | Link below 4 GiB: `-no-pie` and an image base ([Platforms](#37-platforms)) | None |

Why `__ptr32` rather than `u32` integers everywhere (user decision 2026-12-02): one pointer scheme with p2 and its
tools; the IDB's struct headers keep typed pointer members that C written later (patches, decompiled functions)
uses directly; static initializers of pointer words compile in C; the narrowing check catches a host address
reaching game memory; and `Ptr32Widen` keeps every game access visible to ASan and TSan.

Copied from `~/projects/p2-decomp/.agents/port` at 2789458 (itself adapted from sdfport 5be5e7b0): `ptr32_mark.cpp`,
`Ptr32Lower.cpp`, `ptr32cc.cs` (moved flat into `tools/`), `ptr32tools.cmake`. Changes: the narrowing function is
`smtPtr32Narrow`, the host pointer macro `SMT_PTR64`, the tools variable `SMT_TOOLS`. A bump diffs against p2.

### 3.2 Absolute addresses in disc data

A scan of DATA.BIN (1227 entries, 33 MB, split by `DataBinOffsets` in the EXE) counted the
aligned words that hold a PS1 RAM address (80010000-80200000) or a scratchpad address, and those equal to the start of
an IDB name (`disc_pointers.tsv`).

| Files | Words in RAM range | Equal to a name | Verdict |
|---|---|---|---|
| Entries 0-7 (code overlays) | 969 | 432 | Translated with symbols ([Overlays](#7-overlays)) |
| Entries 8-1226 | 1240 of 8.2 million | 32 in 27 entries | No absolute addresses. 1240 is below what uniform random words give (about 4000); every name hit checked is data: 0x8008800C at +0x24/+0x28 in 9 entries is two CLUT colors in a TIM header (`GsTMDdivTNG3` by chance), entry 146 +0x1DC is a CLUT, entry 10's 5 hits lie in compressed TIM data |
| Scratchpad range | 1 word | | Chance |

So a load needs no relocation. Files land in the heap (`UpdateFileRequests` calls `memAlloc` when the request names no
buffer) or in a buffer the request names, both in `smt_data`.

Memory card: `savCardBuildData` copies the party block (`pty` 0x8010BED0 up to `ptySaveEnd`, 5948 bytes, 45 IDB names)
byte for byte. No item in it has a pointer type in the IDB, so saves hold no pointers (unverified at run time: compare
a Redux save at S4).

### 3.3 Loaded records with pointer fields

The scan for in-place fixups (`lw` of a field, an add, `sw` to the same field; `ptr_fixups.txt`) and the libgs
functions by hand find two writers of pointers into loaded data:

| Function | Data | Effect | Host |
|---|---|---|---|
| `GsMapModelingData` (libgs, from `dngLinkModels`, `dngLinkExtraModels`) | TMD file in the heap | Sets bit 0 of the flags word, then adds the object table address to 3 fields of each 28-byte object | Translated, unchanged: the fields hold 32-bit host addresses |
| `fileProcessSoundBank` | Sound bank file | Copies the bank to a new heap block, adds the block address to each entry of its offset table, opens the VAB | Same |

Every other use of a loaded record reads an offset field and adds the buffer address without storing it, which is the
same in any pointer model. The other scan hits are not pointers (`DAGoldCal`, `DAMagCal` add money; `GsMulCoord3`
matrices; libspu locals). The scan follows straight-line code only, so a fixup loop that keeps the sum in another
register for long would be missed (unverified).

### 3.4 GPU packet links

A packet tag holds the low 24 bits of the next packet's address and the length in the top byte; the DMA ends at link
0xFFFFFF. Sites (`ptr_links.txt`):

| Code | Sites | Host |
|---|---|---|
| libgpu `AddPrim`, `ClearOTag`, `ClearOTagR`, `TermPrim`, `_clr`, `_param`, `DrawOTagEnv`, `PutDrawEnv`, DMA setup | `and 0xFFFFFF`, `or 0xFFFFFF` | `AddPrim`, `ClearOTag(R)`, `TermPrim` translated (they only write memory); `DrawOTag`, `DrawOTagEnv`, `PutDrawEnv` native |
| libgs `GsTMDfast*` (16 functions) | 32 link merges `((p ^ tag) << 8 >> 8) ^ tag`, 12 masks | Translated, unchanged |
| `gfxEndFrame` | `ot[70] \|= 0xFFFFFF`: ends the OT early | Translated, unchanged |
| `gfxAddPolyLine` and 18 other game mask sites | Colors (`rgb & 0xFFFFFF \| 0x4C000000` is the polyline code), not links | n/a |
| 113 `sll 24` in game code | Sign extension of a byte (`sll 24; sra 24`) | n/a |

No game code follows a link; only the GPU does. So links stay the low 24 bits of a host address in `smt_data`, and the
native `DrawOTag` rebuilds the next address as `start + ((link - start) & 0xFFFFFF)`, where `start` is the section's
first byte (`Memory::getLinkAddress`). That is exact because `smt_data` spans under 16 MiB; 0xFFFFFF still ends the list
since no packet starts at an odd address. Every OT and packet buffer is in `smt_data`: `gfxOtTags`, `gfxOtTags1`,
`gfxUiOt` and `gfxPrimBufs` (2 x 18432 bytes) in EXE bss, the scratchpad work area `GsSortObject4J` gets, the heap.
Translated code needs no change and no patch: libgpu's native `DrawOTag` is the one place that knows the link format.

Rejected: a native libgs sort to remove the inline links (57 functions with 406 `cop2`; that is a GTE question, not a
link one); aligning `smt_data` to 16 MiB so a link is the offset (measured: lld then pads the executable file by up
to 16 MiB, 13 MiB in the probe).

### 3.5 Constants and compares on addresses

From the scan of every constant address and where it flows (`ptr_code.txt`):

| Pattern | Sites | Host |
|---|---|---|
| Named symbol accessed, stored, passed, returned | game 914 / 191 / 249 / 81, library 930 / 70 / 271 / 9 | Symbol references |
| `bne x, 0x80000000` | game 40, library 22, overlays 8 | Division overflow checks on numbers |
| `bne p, sym + size` | about 45 | Copy loops that end inside one object; the block layout keeps them |
| `andi p, 3` | game 9 | Choose an aligned or unaligned copy; blocks are 16-aligned, so the choice is the PS1's |
| Unnamed address | game 41 accesses, 4 arguments, 4 returned | Offsets inside undefined IDB items (`sndBgmSlots` area, animation slots, HUD tables): base plus offset in the block |
| `or 0x80000000` | crt0 `start` (stack, heap) | `start` is native |
| Window address argument in `D1BSubETargetSet` | 1 | Scan error: `a0` is 0 there (delay slot `move a0, s2`), checked by hand |
| Io, BIOS, `0xA0000000` | libcard patching, libds, libspu, libc `prnt` | Only in replaced libraries |

### 3.6 Scratchpad, heap and stack

| Item | PS1 | Host |
|---|---|---|
| Scratchpad | 1 KiB at 1F800000: `spadWork` (`dngDraw` passes it to `GsSortObject4J`), a stack from 1F8003E4, `spadSavedSp` at 1F8003FC. 28 sites save `sp` there and switch to it around a call (`dngMove`, `dngTurn`, `FieldMapProc`, ...) | `scratchpad`, 1 KiB in `smt_data`, the IDB names as labels in it. The sp switches are dropped: the called function runs on the game thread's stack like any other call |
| Heap | `InitGame` computes base = the window start + `ovlLoadEnd - OverlayBase` rounded up to 2048, aligned to 8, and size = 0x80200000 - base - 0x8000, then calls `memInit`: 80125800-801F8000, 862 KiB. The game's allocator (`memAlloc` 31 call sites, `memFree`) keeps its block headers inside. No code names an address in it (the only constants there are `pBInfo` and `ovlLoadEnd`, variables just past the window) | `heap`, 0xD2800 bytes in `smt_data`. A patch row replaces `InitGame`'s computation with `memInit(heap, sizeof heap)`. Same size, so allocation failures happen where they did |
| Main stack | 32 KiB below 0x80200000 (`stacksize`), boot stack top 801FFF00 | Game code runs on the C stack of a `GameThread` (`include/thread.h`): 1 MiB mapped below 2 GiB (`MAP_32BIT`) with a guard page, so a frame address fits a 32-bit pointer. asm2c makes frame words C locals; a frame whose address escapes (406 functions) or that is accessed unaligned through sp (67) is one `u8 frame[]` array. No sp argument or global. `stack` (32 KiB in `smt_data`) remains for the replay's mapped stack words ([asm2c and the replay](#8-asm2c-and-the-replay)) |
| Reads past the stack top | `scnGetMode` returns 0xFF outside a scene (byte at 800FAE41), and `hudSetInfoPanelLayout` indexes its 48-byte layout table on the stack (layout sp + 0x18) by 24 * mode + 6 * panel: 6120 + 6 * panel bytes past it, out through 0x80200000, which on a 2 MB PS1 mirrors kernel RAM. It reads x, y and speed there (6 bytes). The table address follows the stack depth, static per call chain. Measured on 2 MB Redux runs (no `-8mb`, no driver; Lua pad input and a `bootReturnToTitle` call at GameLoop's VSync call site, ~/.local/state/smt-decomp-work/hud2mb): `InitTasks` > `bootFreeGame` > `hudSetInfoPanelMode` panel 3, table 801FFEF8, reads 802016F2; `bootUpdateReturnToTitle` > `bootFreeGame` panel 3, table 801FFEE0, reads 802016DA; the info panel task from `tskRunAll` while the game returns to the title: `hudUpdateCompassPanel` (dungeon), table 801FFF18, panel 1 after the system menu (80201706), panel 2 after a load (8020170C); `hudUpdateAreaNamePanel` (2D map), table 801FFE38, panels 1 and 2 (80201626, 8020162C). Kernel RAM 80001600-800017FF is BIOS code and the same in all 25 dumps from the title on (5 runs, title, after a load, field, back at the title); the CPU reads equal the dumps. The earlier bytes, taken from `-8mb` driver vectors, were the driver's code at 80200000 | The panel keeps its position and speed (bugs.tsv `hudPanelModeNone`, breaking): the port has no kernel RAM, and the PS1 bytes are BIOS code; the rest of the call is the original |
| Dream panel read | In the dreams (`scnGetMode` 2-4) `hudSetInfoPanelLayout` reads past its stack table, into its callers' frames: stale words of earlier calls. Measured once each on Redux: DREAM 1, mode 2 panel 3 (new game vector, sp 801FFF08 reads 801FFF0A) `EB FF 48 84 01 80`; event 16:16's dream, mode 3 panel 1 (compass panel task, 801FFF66) `12 80 80 80 80 80` and panel 3 (sp 801FFEB0, 801FFF22) `01 80 FC 4A 02 80`; event 1:1, mode 4 panel 1 (area name panel task, 801FFE9E) `00 00 14 6E 0B 80` | The panel keeps its position and speed (bugs.tsv `hudDreamPanelLayout`, breaking): the port's frames do not hold the PS1 stack words; the rest of the call is the original |
| Null message task | `msgCloseTalk` reads its message task's work word (`task + 0x34`) before testing the task. With no task the PS1 reads kernel RAM at 80000034: 0 in the captured runs (newgame vector, session 2 call 0). Close step 1 then reads `work + 30968`, at an address no run has measured | The patch tests the task first. With no task the PS1 reads kernel RAM, which the port does not have, so this fix always applies (bugs.tsv `msgCloseTalkNoTask`, breaking): steps 0 and 2 behave as the PS1 (return 1; kill the null task and reset the step), step 1 closes |
| Null save message task | `savCloseMsg` (memory card check, title) writes a halfword at `task + 60` with the save work's message task (`savWork + 764`) null, then `tskKill(0)`, which returns at once. The PS1 writes 0 to kernel RAM at 8000003C, which no game code reads | The patch skips the write with no task; the rest is the original (kill, clear the slot, return 1) |
| Enemy picture without work | `enmPicShake` (called by `BtAtkDamageApply` when an enemy is hit) writes the shake fields through the picture task's work word. In a battle resumed after a round handed back to the event (op 55 0) the task has no work (Redux probe, event 22:28: task 800B7C90, work 0), so the PS1 copies kernel RAM 800001EC-800001EF to 800001B0 and writes 800001B4, 800001E8 and 800001F6, which no game code reads | The patch skips the writes with no work and returns 2 as the original (bugs.tsv `enmPicShakeNoWork`) |
| Null picture task | `enmPicShake` (called by `BtAtkDamageApply` for each hit enemy) reads the task's work word at `task + 0x34` before testing the task. `BtAtkDamageApply` passes `enemyPics[slot]` with no test; when the enemy's picture task is empty that word is 0, so the PS1 reads kernel RAM at 80000034 (0 in every dump) and skips the writes; the shake fields are the task's work as in the row above | The patch tests the task first and skips the writes with no work or no task, returning 2 as the original (bugs.tsv `enmPicShakeNoTask`, breaking). Reached in soak seed 409 (English, event 30:14 start) |
| Null menu item list | `winMenuInputProc` tests the selected item's word (`itemTexts[cursor]`) with no item list. The PS1 reads kernel RAM from address 0: word 0 is 3 in every 2 MB dump from the title on, `0x33342020` after the antique shop's price texts. Reached in play at the antique shop (event 12:0, 28 reads) and by event 2 9 (bugs.tsv `winMenuItemsNull`) | The port has no kernel RAM, so a null list always counts its items as set, as every measured word from address 0 does (bugs.tsv `winMenuItemsNull`, breaking) |
| Antique price texts | `shopAntiqueListCreate` formats its first four prices (`sprintf` "%7d", IDA call sites 82920F70, 82920F90, 82920FB0, 82920FD0) through text pointers `shopListClearTexts` has just zeroed: the PS1 writes them to kernel RAM 0-7, the last (`"  43000"`) stays (Redux access scan, event 12:0) | Call redirects (`redirect.tsv`) to `shopFormatPrice`, which always drops the writes: the port has no kernel RAM (bugs.tsv `shopAntiquePriceNull`, breaking) |
| Sell list price texts | `shopSellListCreate` formats each bag item's sell price (`sprintf` "%7ld", IDA call site 82920D50) through a text pointer `shopListClearTexts` has just zeroed, the same as the antique shop; the port faulted on the null pointer at every sell list (menu sweep 24:20) | Call redirect to `shopFormatSellPrice`, which always drops the writes: the port has no kernel RAM (bugs.tsv `shopSellPriceNull`, breaking) |
| Sell list of a full bag | `shopSellListCreate` keeps a price text pointer per bag item, up to 256, in `shopPriceTexts`, the last object of overlay 4; `shopListClearTexts` zeroes only 64 (IDA call site 82920A34). On the PS1 entries 64+ lie in the overlay window after overlay 4 and keep the last list's pointers into its freed work, which the first loop's `sprintf` writes through (menu sweep 24:5, 228 items) | tools/data.cs and asm2c.cs size each overlay block as the whole window (the image zero padded, the fill the overlay's size), so the entries stay in the block; call redirect to `shopClearPriceTexts`, which zeroes all 256 (bugs.tsv `shopSellListLong`, breaking) |
| Spirit info title | `ragOpenGemList` opens the spirit info with `ragShowSpiritInfo(work, gem, 0)` (no names, no title); `ragProc` sets the title once Rag's message closes, and `ragInfoProc` measures the title every frame before that (`msgTextLen`, English patch `sub_80129478`, IDA call site 8311B2B0): the PS1 reads kernel RAM from 0, and `fontDrawString` draws nothing for a null text. Every SPIRIT pick at Rag's (rag sweep) | Call redirects (`redirect.tsv`, `enpatch.tsv`) to `ragGetTitleLen` and `ragGetTitleWidth`, which measure a missing title as 0: the port has no kernel RAM (bugs.tsv `ragInfoTitleNull`, breaking) |
| Scroll past the last page | A scroll box (`msgStartScroll`: save screen prompts, `msgRunTalk`) stays in scroll mode after its last page has gone: `msgScrollProc` runs `msgScroll` each frame while the box is open, and `msgScroll` passes the page at or past the page count to `msgScrollPages`. That page was never laid out; its line count is stale heap, and the PS1 shifts that many lines from it, megabytes past the work. In soak seed 313 the count (13107, 20496) is the u, v pair of a `SPRT_16` tile in the freed 2D map work (`m2dWork` + 0x4310, frame 1 tile 8). The heap is the game's own allocator on a heap of the PS1's size, so with the same allocation history the PS1 reads the same leftover: a game bug, not a port layout difference | Call redirect to `msgScrollCurrentPage`: the fix (bugs.tsv `msgScrollPastEnd`) skips a page past the count; original makes the writes that stay in the work and skips the rest |
| Unreserved draw mode | `evtTypeProc` (typed event text) writes a `DR_MODE` at `gfxPrimPtr` and sets the pointer back to it. A prim allocated after it in the frame takes the same words and is linked into a second OT slot: the list loops. In play the letterbox command (7C 1) hides the HUD first, so nothing allocates after it; event sweep 8:32 (started without its caller 8:28) has the HUD moon panel do it. Redux draws the loop (its loop check misses it) until DMA bus errors stop the game | Original builds the same list and `drawOTag` aborts on it. The fix (bugs.tsv `evtTypeDrawModeUnreserved`) is the call redirect `evtTypeSetPrimPtr` (`redirect.tsv`), which sets the pointer past the `DR_MODE` |
| Out-of-bounds scan | Redux smt-trace's access scan classifies every game load and store by region and frame (null, kernel, mirror, stack outside the own frame, stale stack and heap bytes, freed heap, block crossings). Runs: 2 MB loads (dungeon and 2D map, return by call and by system menu), new game to DREAM 1, the six driver phase scripts and 277 driver sweep runs at 8 MB. Sites the port does not reproduce by itself are the rows above; heap leftovers and freed-block reads match when the heap history matches (same allocator, same layout); stale frame words are read as 0 (zeroed frame arrays) | Each site is a `src/bugs.tsv` entry (docs/bugs.md). A read with no PS1 value the port can reproduce (kernel RAM, stack words of other calls) always takes the fixed path |
| Access check build | | `SMT_CHECK_ACCESS` (preset `linux64-check`, Linux only): asm2c `translate ... check` routes every access outside the own frame through `a2cCheckAccess` (`src/access_check.cpp`) with its IDB pc, and frame arrays register their range while the function runs. Logged once per pc and kind: outside game memory (a zeroed scratch word is used instead), in no block, past a block end into a block not contiguous on the PS1 and the host, across blocks, in the thread stack outside every frame array, across frame arrays. `a2cBadRead` logs and returns, and its callers use 0. The phase tests and save-load pass in it and log only reads of native argument words (`host`, the driver's `gameArgs`) |
| crt0 `start` | Clears bss up to the window, `InitHeap` (BIOS heap) at the window, calls `main` | Native: the section is zeroed by the loader, the BIOS heap is not used by game code |

### 3.9 Windows build

Preset `win64-release` (`cmake/mingw.cmake`, llvm-mingw 20261117 and SDL3 3.4.16 built from source with it, both pinned
by `tools/setup.cs` into `tools/llvm-mingw` and `tools/sdl3-mingw`), cross-compiled from Linux, linked static. SDL's
dynamic API still loads another SDL3 when a player sets SDL3_DYNAMIC_API.

| Part | Windows form |
|---|---|
| Layout | `--image-base=0x50000000 --disable-dynamicbase --disable-high-entropy-va`; the game section `smt_data` ends below 4 GiB. COFF has no `__start_`/`__stop_` symbols: blocks go in `smt_data$m` (`SMT_DATA_SECTION`), `section_coff.cpp` puts a marker in `$a` and `$z`. ELF uses `section_elf.cpp` |
| Game objects | lld has no `-r` for COFF: `build link-game` renames every global the host does not use to `game.NAME` (objcopy) and writes an archive linked whole, instead of `game.o`. The replay is not built |
| Host names | A native named as an OS function (`EnterCriticalSection` in kernel32) is in `HostNames`, so its linker symbol is `game.<name>` |
| Game thread | `src/thread_windows.cpp`: four 1 MiB stacks reserved before `main` at the first free range from 0x10000000 below 2 GiB (GPU drivers later reserve up to 1 GiB of low address space at a random address; measured: then no free 1 MiB below the image base on some starts), a fresh search when all four are taken, the used ranges logged when none is free, lowest 64 KiB PAGE_NOACCESS, a plain Windows thread that switches to that stack and sets the TEB stack bounds. Linux: `thread_posix.cpp` (MAP_32BIT) |
| Shaders | HLSL to SPIR-V and DXIL with shadercross; `createShader` picks the format the device reports (D3D12 on Windows) |
| Paths | The default disc folder is `data` and the memory card `saves/memory-card.mcd` (windowed runs, folder created on the first save; an old `memory-card.mcd` beside the exe is moved there once), logs in `logs`, all beside the exe |
| Input | Keyboard as on Linux, plus E and R for L2 and R2. SDL gamepads: every one connected, buttons by PS position, left stick and triggers as D-pad, L2 and R2 |
| Tests | doctest's windows.h clashes with game names, so its implementation is `tests/doctest_main.cpp`. The tests run from a folder with `data` beside them (`tools/bin/verify windows-tests`). Not built or run: replay, `data` check (reads ELF), phase and frame tests (Redux data on Linux) |
| Package | `cmake --build --preset win64-release --target package` writes `build/win64-release/package`: kichijoji.exe, data (copy of the build disc folder), README.txt (`docs/windows-readme.txt`), LICENSE.txt, NOTICE.txt, LICENSES |

### 3.7 Platforms

`__ptr32` is a Microsoft extension that clang implements as address spaces 270-272. Probes (clang 23.1.6, a marked
unit with pointer initializers, built through `ptr32-lower`):

| Platform | Status |
|---|---|
| Linux x86-64 | Measured: the port's presets (`ptr32`, `ptr32-asan`, `ptr32-tsan`, `ptr32-narrow` tests (Linux)), `-no-pie` at 0x50000000, `R_X86_64_32` words |
| Windows x86-64 | Measured with a probe: llvm-mingw 20261117, `--image-base=0x50000000 --disable-dynamicbase`, words as `IMAGE_REL_AMD64_ADDR32`; the program ran on the Windows host and read through both pointers. mingw's `_mingw.h` defines `__ptr32` and `__ptr64` as nothing, so hand-written `__ptr32` after a mingw header is lost (measured: 8-byte pointer); marked units are not affected, since the marker inserts the keyword after preprocessing. `ptr32cc` also runs for the mingw target ([Windows build](#39-windows-build)) |
| Linux arm64 | Measured with a probe: clang accepts `__ptr32` for aarch64 (address space 271; a pointer is loaded with `ldr w` and the `x` register used as the base, zero-extended), the pass lowers initializers to `R_AARCH64_ABS32`, `-no-pie` at 0x50000000 links against `~/.local/opt/aarch64-sysroot` and the program runs under qemu-aarch64. TSan calls are present in the marked code; sanitizers not run on arm64. Not a planned target |
| Windows arm64 | Unverified: the probe links (`IMAGE_REL_ARM64_ADDR32`, words correct in the image); not run, no arm64 Windows host |
| macOS x86-64, arm64 | Unverified, and the default layout breaks: executables get a 4 GiB `__PAGEZERO` and load at 0x100000000, and ld64.lld truncates a 32-bit word without an error (measured: `p` held 0x00008004 for 0x100008004). With `-pagezero_size 0x10000` the words are right, but arm64 ignores `-no_pie`, the words get no rebase entries, so a slid image breaks them, and whether macOS runs such an image is not known (no Mac to test). No macOS build yet |
| riscv64 and other targets | No `__ptr32`: clang ignores it there (measured, riscv64: 8-byte pointer, `R_RISCV_64`) |

### 3.8 Data writer

`tools/data.cs write` runs at configure over the IDB export (`tools/ida/export.py`: segments, functions, names,
pointers, jump tables, types) and the disc files (`build disc`), and writes one marked unit per block into
`build/<preset>/data`. `build link-game` links the blocks and the function stubs with `ld -r` and makes every symbol
local except the block symbols, so game names such as `memcpy`, `rand` or `stack` never meet the host's.

| Item | Design |
|---|---|
| Blocks | `smtData_<block>` per IDB segment: `TEXT` (the whole EXE image, code included, from `SLPS_031.70`), `bss` (800B7800), `window` (the overlay load buffer, `OverlayWindow`), `data0000`-`data0007` (file bytes up to the segment end; the file's sector padding past it must be zero), `scratchpad`, and the RAM tail split into `vars` (80125360-80125800: `pBInfo`, `ovlLoadEnd`), `heap` and `stack` at the addresses of [Scratchpad, heap and stack](#36-scratchpad-heap-and-stack). The kernel area 80000000-80010000 has no block. `Memory` takes the scratchpad, heap and stack from these symbols |
| Overlay images | `smtImage_dataN`: a `const` copy of the overlay block with the same initializer, so its pointer words name the live block's symbols ([Overlays](#7-overlays)) |
| Labels | Every IDB data name (kind D) in a block; window names `ovlX` that stand for an overlay item `X` are aliases, not labels. Function names are host functions; until asm2c gives them bodies, each one a pointer word names gets a stub that calls `smtMissingCall` (plain C, since it passes a host string) |
| Pointer words | Rules from the export: `offset`, `typed`, `named` become references; `jumptable` words keep their PS1 values; `number` words (in a typed non-pointer item) stay numbers. The target is the IDB's word, rebased by the overlay delta when an overlay word still points into the window, not the export's first data xref: 11 offset words have an xref to another item. A target that is a function start becomes the function; inside a block, the IDB name that holds it plus the offset, else the block plus the offset; a window target named `ovlX` binds to `X` (18 words). `offset` words whose value is no game address stay numbers: 7 zero, 81 io registers (libcd, libds), 192 IDA offset marks on string and table bytes |
| Report | `report.tsv`: every word kept as a number or bound with a note (`number`, `null`, `io`, `not an address`, `xref`, `window`, `named`, `value` when the disc word differs from the IDB's target) |
| Layout | `tools/data.cs layout` turns the IDB's declarations into `types.h` for marked units (IDA's `__fixed`/`__at` structs get explicit padding from `types.tsv`, a typedef per struct, union and enum tag, C integer keywords) and `layout.c`, a marked unit of `_Static_assert`s of every struct's size and member offsets. A size that is not a multiple of the alignment (`amapWork_t` 0x163F, IDB) is checked rounded up |
| Check | ctest `data`: `data check` reads the linked `kichijoji` (ELF symbols and section bytes) and compares every non-pointer byte of each block and image with the disc files, every pointer word with the host address of its target, every label with its block offset, and the `smt_data` bounds. Measured: 2488028 bytes, 2437 pointer words (2161 in blocks, 276 in images), 3245 labels, `smt_data` 0x229098 bytes |

## 4. Threading

PS1 SMT1 has one game thread (no BIOS threads: TCB 4 in SYSTEM.CNF, no `OpenTh`/`ChangeTh`) plus interrupt
handlers. The game never masks interrupts (`EnterCriticalSection` appears only in libpad, libcard and libcd's
`StUnSetRing`, all replaced). The cooperative task scheduler (`tsk*`: 128 slots, priority list from `tskRootPtr`,
one run per frame from `GameLoop`, then a draw pass by work kind, kills deferred to `tskFreeKilled`) is game code
and stays on the game thread.

| Thread | Runs | Touches game memory |
|---|---|---|
| Process main thread | SDL events, window, swapchain acquire and present | Never |
| Game thread | `main` of the EXE, `GameLoop`, tasks, all translated code; GPU command recording; readbacks | Yes; holds the interrupt mask in its critical sections |
| Render submit | The renderer's SDL GPU work for each `DrawSync` | Never; runs only while the game thread is outside the renderer |
| Vblank thread | Counts a vblank, mixes the period that ends there, runs the handlers and the game's slots, wakes the waiters | In `HandlerKind::gameMemory` handlers and the slots, holding the interrupt mask |
| SDL audio callback | Releases vblanks by the device's demand ([SPU service](#22-spu-service)) | Never |
| CD loader | Reads the disc files into memory once at start | Never |

No lock serializes game code. The interrupt mask (`InterruptMask` in `Runtime`, one mutex) stands for the PS1's
interrupt masking: the vblank thread holds it while the handlers and game callbacks run, game code takes it in
`EnterCriticalSection` and `ExitCriticalSection` (not counted, as on the PS1) and the driver while it writes the pad
buffer. It nests on the holding thread, and a runtime wait releases the caller's hold so that handlers can run.
`Vblank` keeps the count, the wait target and the stop under its own mutex and condition variable; `VSync`, the only
blocking runtime call (`DrawSync`, `DsSync` and `MemCardSync` return at once), waits there, and the game thread wakes
after the vblank's handlers. Audio and timer vblanks run beside game code, as interrupts do on the PS1; free
(headless) vblanks run only while the game thread waits for one, so headless runs stay deterministic. A handler is
`HandlerKind::service` (only its service's state, under the service's own lock: the audio mix, the display) or
`HandlerKind::gameMemory` (the pad buffer), which runs holding the mask like the slots. There are no spin waits: every
wait is a condition variable wait for a vblank count.

| Item | Host form |
|---|---|
| Vblank pacing | 59.828 Hz: 53.693175 MHz / (3412.5 * 263), NTSC 240 lines, the line length Redux measured on SCPH-1001 and 5501. Windowed: the audio device (`VblankPacing::audio`, [SPU service](#22-spu-service)); each released vblank runs once, late ones in a row. `VblankPacing::timer` (the host clock; one further behind than a period is dropped and counted in `Vblank::dropped`) is left for tests (`--timer-vblanks`). Headless: a vblank runs only when the game thread waits for one, so runs go as fast as the game idles and the vblank count per frame is exact |
| Services as built | The `Runtime` holds the services (`cd`, `pad`, `card`, `spu`, `audio`, `renderer`); natives live in their service's unit (`src/card.cpp`, `cd`, `gpu`, `movie`, `pad`, `spu`; `bios.cpp`; `libc.c` for names libc defines), built as the object library `services` linked into `kichijoji` so they win over the weak aborting ones (never an archive: an archive member is not pulled for a symbol the weak stub already defines), and reach it through `getRuntime()`. The GTE is `getGte()` ([GTE unit](#21-gte-unit)); `src/gte.cpp` with the exact natives is a second object library linked into both `kichijoji` and `replay`. `GameLoop` is a patch row that calls `smtEndFrame` (`GameRun`: limit and stop token) so main returns. Pad data is written by `Pad::onVblank` before the slots, port 2 is `FF`. The card completes each command when it is issued and `MemCardSync` returns the result; a new card answers `MemCardExist` with 3 once |
| Handler order | As libetc's `trapIntrVSync`: `Vcount` += 1, then slots 0 to 7. Slot 0 `DS_vsync` (cd service: runs the game's `DsReadyCallback`/`DsDataCallback`), slot 4 `sysVSyncCallback` (translated: `sndUpdateBgm`, `SsSeqCalledTbyT`, `DAPlayTimeTick`), slot 7 `_memcard_vsync` (card service). The audio handler mixes the period that ends at the vblank, then the pad service writes input, both before the slots (libpad's SIO work runs in the vblank interrupt) |
| CD reads | No CD timing: `DsRead` copies the sectors at once on the game thread (`Cd::read`), and `DsReadSync` reports 0 left, or -1 when no file holds the sector. A loader thread (`Cd::startLoading`) reads every disc file into memory at start; a read copies from there, or from the file until its load is done |
| `DrawSync` | Returns at once: drawing is recorded and submitted in order, and a CPU read of VRAM waits for the GPU itself ([GPU: renderer, VRAM and StoreImage](#6-gpu-renderer-vram-and-storeimage)) |
| Audio | The vblank thread mixes under `Spu::mutex`; libspu natives on the game thread change the state under the same mutex. SDL's audio thread only reads the stream and releases vblanks. Headless: nothing plays, the mix runs the same |

Shared state between the vblank side and the game thread is listed in `src/threading.tsv`: a row per site with the
functions involved, the PS1 assumption it relied on (an interrupt runs between two instructions) and the host fix.
Rows whose fix starts with "interrupt mask" are applied by asm2c (`--threading`): each listed translated function
becomes a wrapper that takes the mask (`smtMaskInterrupts`, nesting), calls the static body and releases it. That
covers the game-side accessors of the 13 globals below, the play time functions and every translated libsnd function
(the sequencer tick in slot 4 changes the same tables). Native rows (driver pad writes, snapshots, the GPU dump, the
callback slots) are fixed in their units.

| Global | Vblank side | Game thread side |
|---|---|---|
| `FileRequests` | `RequestDataBinFile` (from `sndUpdateBgm`) | `InitDataBin`, `UpdateFileRequests` |
| `fileReqTable` | `RequestDataBinFile`, `fileCheckLoaded` | `InitDataBin`, `UpdateFileRequests`, `fileGetData`, `fileIsAllDone` |
| `OverlaySlots` | `IsOverlayLoaded` | `GetOverlaySlotPrev`, `SetOverlaySlot`, `ovlClearSlots` |
| `sndBgmSlots` | `sndCloseBgm`, `sndFreeBgm`, `sndSetBgmFade`, `sndStartBgmFade`, `sndUpdateBgm` | `sndGetBgmState`, `sndGetPlayingBgm`, `sndInit`, `sndIsBgmBusy`, `sndPlayBgm`, `sndSetBgmCmd`, `sndSetBgmState`, `sndStopAllBgm` |
| `sndBgmIdVols` | `sndGetBgmVol` | `sndSetBgmIdVol` |
| `sndFreeRing` | `sndFreeBank` | `sndFreeOldBanks` |
| `sndState` | `sndUpdateBgm` | `sndGetSeqVol`, `sndInit`, `sndKeyOn`, `sndPlaySeq`, `sndSetMasterVol`, `sndSetMono`, `sndSetSeqVol`, `sndSetStereo` |
| `sndBanks` | `sndFreeBank`, `sndGetBankId`, `sndGetSeqAddr`, `sndGetVabId`, `sndSetBankId` | `sndInit`, `sndSetBank` |
| `pty_ptr` | `DAPlayTimeTick` | 183 functions (party and save data accessors) |
| `ptyPlayTime`, `ptyPlaySec`, `ptyPlayMin`, `ptyPlayHour` | `DAPlayTimeTick` | `DAPlayTimeClear`, `DAPlayTimeGet`, `ptySetPlayTime` |

`movDctOutCallback` shares `movDecodeState`, `StCdInterruptPending` and `m2dMapDataPtr` (reused as the movie
buffer) with the main thread; it goes with the movie code. The DMA and CD callbacks inside libgpu, libspu, libpress,
libds and libcd go with their libraries.

Spin waits (`polls.tsv`, `survey_loops.txt`): game code has no loop that polls memory without a call. Its polling
loops call `VSync`, `DrawSync`, `StGetNext` or `DsControl` (`GameLoop`, `movPlay`, `movOpen`, `movGetNextFrame`,
`movStartRead`): the first two become waits, the movie loops go with `movPlay`. The library spins (`v_wait`,
`get_alarm`, `DsSync`, `CD_datasync`, `MemCardSync` loops, `SpuIsTransferCompleted`, `chkRC2wait`) go with their
libraries.

Checks: the `linux64-tsan` preset runs every test, the boot test and `boot-timer` (a battle with `--timer-vblanks`,
vblanks beside the game thread); `tests/vblank.cpp` checks that a critical section holds off `gameMemory` handlers.

## 5. VSync semantics

From libetc in the IDB (`VSync` 80080A2C, `v_wait` 80080BA4, `trapIntrVSync` 80081354):

| Call | PS1 behavior | Native |
|---|---|---|
| `VSync(-1)` (n < 0) | Returns `Vcount`, the vblanks since `ResetCallback` | Returns the vblank count |
| `VSync(1)` | Returns at once: root counter 1 (hblanks) since the last `VSync` wait, 16 bits | Returns lines of the virtual clock since the last wait (263 per vblank, 16 bits) |
| `VSync(0)` | Waits for the next vblank (`v_wait(Vcount + 1)`); in interlaced mode also for the field to flip; sets `vsync_last = Vcount` | Waits for count + 1. SMT1's display is not interlaced (field wait not modelled; checked at S5) |
| `VSync(n)`, n > 1 | Waits until `Vcount >= vsync_last + n - 1`, then for the next vblank, then sets `vsync_last`. So a frame waits at least one vblank and holds n vblanks per frame when it fits; `GameLoop`'s `VSync(2)` runs the game at 30 fps | Same, on the vblank count |
| Return value | The hblank count before the wait | Same formula; no game caller reads it (the 13 game sites overwrite `v0` first) |
| Timeout | `v_wait` gives up after n-1 << 15 polls and prints `VSync: timeout` | None: the vblank clock always advances |

`VSyncCallback(f)` is `VSyncCallbacks(4, f)`; libds uses slot 0, libmcrd slot 7. `SsStart` would install
`SsSeqCalledTbyT` as a vblank callback only in tick modes other than `SS_NOTICK`.

## 6. GPU: renderer, VRAM and StoreImage

Measured (IDB, driver runs): the game draws through libgpu's OT path. Per game frame `DrawOTag` 3 (two game OTs
and the UI OT), `ClearOTagR` 2, `ClearImage` 1, `DrawSync` 1; `GameLoop` paces with `VSync(2)` (30 fps). Packets come
from libgpu's `SetPoly*`/`SetSprt`/`SetLineF2` and the game's own setcode sites (0x28, 0x2C, 0x38, 0x40, 0x64, 0x74,
0x7C), libgs `GsSortObject4J`/`GsTMDfast*` (GT3, GT4), `GsSortBoxFill`, and the
draw mode, texture window, draw area and offset packets of `PutDrawEnv`/`SetDrawMove`. VRAM traffic: `LoadImage` 21
sites (233 per boot movie), `ClearImage` 6, `MoveImage` 1 (`gfxMoveImage`), `SetDrawMove` 1 (`dngSplitFxDraw`, a frame
copy inside an OT), `StoreImage` 3 (`enmPicDissolveInit`; `gfxClutFadeInit` and `gfxClutSetSolid` read CLUTs back), all
per effect, none per frame. `FntFlush` is never called.

The design follows p2's gu renderer (`src/gu.cpp`, `src/gu_render.cpp`, `include/gu.h`): the game
thread records draws with a state snapshot into a frame command list, one submit renders them, SDL GPU objects are
cached by state key, readbacks wait on a fence, and the main thread only presents.

| Item | Design |
|---|---|
| Level | libgpu's hardware entry points native in `gpu.cpp` over a `Renderer` (`renderer.h`, `renderer.cpp`, `render_gpu.cpp`); the packet builders stay translated. No GP0/GP1 port, no DMA model: packets are decoded where `DrawOTag` finds them |
| Thread | The libgpu natives record on the game thread. `DrawSync` hands the frame's commands to the renderer's submit thread, which takes them out of the recording (redraw jobs, repeat check), then records and submits the SDL GPU work (and waits for the window's present when one is due) while the game goes on. With the window's slots, the first draw after a present takes the present's commands on the game thread and the submit thread runs them, so the game records the next frame during that wait. Recording waits only for a take in progress; other entry points wait for the submit thread to finish. `StoreImage`, `readVram` and snapshots submit on the game thread and wait. The device belongs to the renderer in `Runtime`, the swapchain stays on the main thread |
| OT walk | `DrawOTag(ot)` follows the links at the call ([GPU packet links](#34-gpu-packet-links), `Memory::getLinkAddress`) until 0xFFFFFF; the game keeps packets until `DrawSync`, so reading them at once is exact without DMA timing. Each packet is decoded by its GP0 code: polygons 0x20-0x3F (flat, Gouraud, textured, 3 and 4 points), lines 0x40-0x5F (polylines end at 0x5xxx5xxx), rectangles 0x60-0x7F (free, 1, 8, 16), fill 0x02, VRAM copy 0x80, and the state codes 0xE1-0xE6 (draw mode and texture page, texture window, draw area corners, offset, mask). A code outside those aborts with the packet's address |
| Command list | One per frame, in game order: draw batches, uploads (`LoadImage`), fills (`ClearImage`, 0x02), copies (`MoveImage`, 0x80). A batch is a range of the frame's vertex buffer plus a state key (blend mode, mask, draw area scissor); texture page, CLUT, texture window and flags are vertex attributes, so most of a frame is one batch per blend mode change |
| Vertices | Integer PS1 coordinates plus the draw offset, 8-bit color, 8-bit UV, texture page and CLUT words, flags (raw texture, dither, semi-transparent). Quads become the triangles 1 3 2 then 0 1 2, rectangles two triangles with the PS1's UV per corner, lines one pixel wide quads. PS1 culling rules (polygons over 1023x511 dropped, a quad whole) are applied at decode. With geometry precision subpixel, a polygon vertex whose word the GTE's screen table holds ([GTE unit](#21-gte-unit)) gets its fraction in 1/256 pixels (`subX`, `subY`), and a polygon with one such vertex is flagged `subpixel` whole. Such a polygon is 3D: with `render.texture_filtering` bilinear, its textured vertices get the flag `filtered` (the table is on when either setting asks for it). Opaque sub-pixel polygons grow by half a pixel along their outline (`getGrowth`), each moved vertex taking color and UV along the triangle's gradients (UV fraction in `subU`, `subV`), so meshes that met on whole PS1 pixels leave no gap. Textured vertices carry `uvLimits`, the polygon's UV range less the texel on a right or bottom edge where the UV changes half a texel a pixel or more: the PS1 never draws that texel, often a border. Sub-pixel and filtered texels clamp to it. Polygon vertices also carry their triangle as the PS1 walks it (`setEdges`): vertices sorted by y, the side of the long edge, and the per pixel 16.16 steps of color and UV along a row from the middle vertex's distance to the long edge, as Redux's `setupSections3` |
| VRAM | One 1024x512 B5G5R5A1 render target holding the PS1's 15-bit words, the mask bit in alpha. At internal scale N (`render.internal_scale`, docs/settings.md) the target is N x 1024 by N x 512, and with `render.dithering` off it is R8G8B8A8 (true color, no dither, blend factor 0.5). Commands, the CPU shadow and every read stay in 1x coordinates and values: polygons and lines are shifted so the top-left target pixel of each VRAM pixel is covered as at 1x and reads the top-left texture pixel of the PS1's texel (other target pixels step through texture pixels from there), dithering works on 1x pixels, and a scaled target's uploads and fills go through a 1x B5G5R5A1 staging texture and the resample shader, its readbacks through a 1x readback texture of each VRAM pixel's top-left target pixel (`resample.vert` outputs only the position: paired with the display vertex shader, whose TEXCOORD0 the resample shader does not read, D3D12 refused the pipeline). So a scaled target reads back the 1x pixels exactly. A settings change waits for the next `DrawSync`, then rebuilds the targets and uploads the shadow |
| Sample copy | Vulkan and D3D12 cannot sample the bound target, so shaders read a second 1024x512 texture. Draws, uploads, fills and copies mark 64x64 tiles dirty; before a batch samples a dirty tile the render pass ends, the dirty tiles of the sampled pages are copied, and the pass resumes. |
| Shaders | One HLSL vertex and fragment pair. Vertex: PS1 pixel to NDC over 1024x512, draw area as scissor. Fragment: 4, 8 and 15-bit texels rebuilt from the sample copy (CLUT lookup for 4 and 8), texture window, texel 0x0000 discarded, modulation `color * texel / 128` saturated unless raw, 4x4 dither where the draw mode asks (Gouraud polygons and lines only: Redux does not dither flat textured polygons), output as 5-bit steps. Polygons: the vertex shader shifts them by half a pixel so the rasterizer's center samples land on pixel corners (the PS1 covers a pixel when its top left corner is inside, left and top edges included); the fragment shader recomputes the row's left edge x and values exactly (x and color by `delta * row / height` in 16.16, UV by a truncated per-row step), then the pixel's value from the row's first pixel by the row steps, rounded at half, in 32-bit integers. A `subpixel` polygon is not walked: its color and UV are the rasterizer's, at the target pixel's top left corner (the same half pixel shift), rounded at half and UV clamped to the polygon's range. A `filtered` polygon's texel comes from four taps around its UV (texel centers at whole UVs), clamped to `uvLimits`, then the texture window; texel 0x0000 taps weigh 0, the pixel is drawn where the rest weigh at least 0.5, color renormalized, STP from the heaviest tap. Compiled offline by a pinned SDL_shadercross in `tools/bin` (`tools/setup.cs`, as p2) to SPIR-V, DXIL and MSL, embedded at build |
| Semi-transparency | Per texel by its STP bit (untextured: the whole primitive). Dithered colors are dithered to 5 bits before the blend, as the PS1 does (below). Pipelines by blend mode with factors (ONE, SRC_ALPHA): the shader outputs `F*k` and alpha `k'` so modes 0 (k = 0.5), 1 and 3 (F/4) are one pass where opaque texels output alpha 0. Mode 2 (B-F) needs a different blend op, so its batch draws twice: opaque texels with no blend, then STP texels with reverse subtract |
| Mask bit | Set-mask (0xE6 bit 0) writes alpha 1. Check-mask (bit 1) needs the destination mask: a stencil copy of alpha, or a split pass |
| `LoadImage`, `ClearImage`, `MoveImage` | Applied to the CPU shadow at once (a 1 MiB `u16` copy written on the game thread) and recorded: upload through a transfer buffer, fill as an unblended quad, `SDL_CopyGPUTextureToTexture` (through a temporary where source and destination overlap) |
| `StoreImage(2)` | A rectangle no recorded draw, fill or copy touched since its last readback comes from the CPU shadow without a GPU wait. Otherwise the renderer submits, downloads the rectangle into a transfer buffer, waits on the fence (a scaled or true color target through the 1x readback texture first), writes game memory and the shadow |
| `DrawSync` | Hands the frame's recorded commands to the submit thread and returns 0 (no hardware timing); `DrawSyncCallback` keeps the game's function, never called, as now |
| Display | `PutDispEnv` and `GsSwapDispBuff` give the display rectangle and the color depth. At each swap the game thread copies the rectangle into a screen texture (a ring of 2 per internal scale, kept until exit since the window may still show one) through a display shader that also reads 24-bit mode (movies); the main thread draws it into the swapchain with the present shader (`Present`, `src/present.cpp`, `present.frag`): the picture rectangle by aspect, integer scale and overscan crop, black around it, brightness as each channel to the power 100 / percent, and the screen filter. Nearest takes, for target pixel x of a picture `area.w` wide, screen pixel `crop.x + (2x + 1) * crop.w / (2 * area.w)` in integers (the pixel under the center, a center on an edge taking the right or lower one), so it is the same on every backend; sharp bilinear interpolates only the band across the edge between two screen pixels. The crt filter is Real CRT Phosphor's passes (`CrtFilter`, `src/crt.cpp`, `crt_*.frag`, docs/settings.md Stage 2 part 4): signal and glow at the PS1's size after a box average of the internal scale, beam, mask and blur at the picture's size, into the picture's rectangle. `--dump-window` writes the frame as the window shows it at `display.scale` (or `--dump-window=WxH`) to `window-N.png`. `--dump-screen` writes the screen shown at a `--dump-frame` to `screen-N.png` at the internal scale |
| Headless | `GpuMode::offscreen` creates the same device without a window; the renderer runs unchanged, only present is skipped. On this machine the device is dzn (Vulkan over D3D12) |
| Checks | doctest for the packet decoder (every code above, links, polyline ends); an offscreen render test per primitive kind and blend mode against expected VRAM; `StoreImage` of a drawn rectangle; the title frame against Redux (below) |
| Frame dumps | `kichijoji --dump-frame=N` writes all of VRAM to `vram-N.bin` (1024x512 little-endian 16-bit) after GameLoop's `DrawSync` of frame N, numbered from 1, at 1x at any internal scale; `--dump-screen` adds the screen shown as `screen-N.png`. Redux (branch smt-trace) writes the same at each driver tag; `tools/bin/driver frame R OUT` tags driver frame R, whose hook runs at that point too. `tools/framediff.cs` counts differing 15-bit pixels and writes diff PNGs |
| GPU dumps | PCSX-Redux's dump format (ps1dev GPUDUMP.md v1r1, `gpudump.h`): a magic, then packets of a header word (type, length) and words. `GpuDumpWriter` (`--write-dump=FILE`, from boot or after frame `--write-dump-from=N`) writes the state restore (GP1 reset, all of VRAM as one 0xA0 upload, 0xE1-0xE6, the display as GP1 08/06/07/05/03), the trace begin marker, then each OT packet's GP0 words, `ClearImage` as 0x02, `LoadImage` as 0xA0 with its pixels, `MoveImage` as 0x80, `StoreImage` as 0xC0 and a throw away packet, `PutDispEnv`/`SetDispMask` as GP1 words, and a vsync per vblank. `GpuDumpPlayer` (`--play-dump=FILE`, headless, `--dump-frame` counts vsyncs) cuts the GP0 stream into commands by their lengths and runs them through the packet decoder and Command path; 0xA0 uploads wrap at VRAM's edges, GP1 sets the display state, a vsync presents and submits. `--play-until=N` stops after command N and writes `vram-command-N.bin` and with `--cut-dump` the dump through it. `tools/redux_gpudump.lua` records (`Record`) and plays (`Play`) dumps in Redux; `tools/gpudump.cs` compares VRAM per vsync and bisects for the first command that differs. The format has no guest pc, so a command is named by its index, vsync, file word and words. A dump holds no screen table, so it plays with original geometry whatever `render.geometry_precision` says |

Title frame (measured): Redux frame R is the port's frame R + 38 on the title screen, since CD reads take no frames
here. Port frame 653 against Redux frame 615 (`title-615` in the work data's `port/frames`): 0 of 524288 VRAM
pixels differ, both draw buffers included; so do the 18 frames sampled between Redux 350 and 700. Before Redux frame
350 the title's logo reveal and background fade are out of step with each other by different offsets (game timing,
not the renderer). The title draws only sprites (0x64-0x66) and the 0x80 copy, so the threshold for this frame is 0
pixels.

Polygon scenes (measured, design 2.4 frame offsets, every 10th Redux frame; display 320x240 and all of VRAM): the
dungeon corridor went from 25530 display pixels (51063 VRAM) per frame to 0 in all 89 frames; the event from 4700
(11144) on average to 0 except the text cursor's blink phase (8-90 pixels) and frames where a press lands on another
frame of the text; the battle from 25080 (51090) to 2676-2691 (6287-6317), all in the enemy ([Driver scripts](#24-driver-scripts)). Before,
the shader interpolated at pixel centers in float and dithered flat textured polygons; the differences were 1-2
steps across every polygon. The field map keeps 105-151 pixels in a band at y 199-200 (and 439-440 in the other buffer)
that cycles every 130 frames: the encounter gauge, four dithered Gouraud quads whose blue wraps from 0 to 0xFF. It is
the same buffer parity as below: Redux holds the gauge of 0x4F in buffer 0 and 0x4B in buffer 1, the port the reverse,
and rasterizing Redux's packets as Redux's walker does reproduces both dumps exactly (renderer test, and 0 of 244
pixels differ for each). `phase-fieldmap` skips the gauge rows.

The new game's dream face (1282 pixels, every texel of the face, one or two steps brighter at R800/P684) is the
face's pulse, not the renderer. The face is a flat modulated semi-transparent quad (0x2E, average blend, 4-bit
texture, all three CLUT colors with STP set) whose color steps by 4 per draw between 0x60 and 0x80. The PS1 average
(B + (c * m >> 7)) >> 1, which both Redux and the port compute, fits all 1282 pixels with the port at m 0x74 and
Redux at 0x68 and the same background. The port's display buffer 0 holds every other draw, so its dumps show only
m 0x60/0x64, 0x6C, 0x74 and 0x7C; Redux's buffer 0 has the other parity (0x68), and no port frame matches. `phase-newgame` skips the face.

GPU dumps (measured, data in the work data's `gpudump`): Redux's dump player made the GPU without setting its dither
from the settings, so it never dithered (smt-trace commit a03292ced fixes it; after it the player equals Redux live).
Redux dumps of the driver scripts played by the port against Redux's player, every vsync: battle (600 vsyncs, 155854
GP0 commands), field map (1000), event (1000) and new game (1400): 0 pixels differ in every vsync, and 0 against
Redux's own VRAM at the last one. So the field map gauge and the dream face above come from game timing only; the
renderer draws the same packets the same way. The other way, the port's dump of `phase-battle` (from frame 150, 1790
vsyncs) loads in Redux's player; 84 vsyncs differ (1027-1110, 22 to 20082 pixels, every one by a single 5-bit step).
The first command that differs (`gpudump bisect ... 1026-1027`) is 260838, `3B6F473B`: a semi-transparent Gouraud
quad of one color, average blend, dither on. Redux blends in 8 bits and dithers the sum; the port dithers the color and
blends after, as the PS1 does (below). The ctest `gpudump-battle` plays battle.gpd against Redux at vsyncs 200, 400 and 600, 0 pixels.
`ClearImage` of a rect whose x or width is not a multiple of 16 fills it exactly in the port; the GPU (and the 0x02
command in a dump) rounds x down and the width up to 16. None of the 2895 fills in the five dumps is unaligned.

Dither and blend order (known Redux divergence): the PS1 dithers a dithered primitive's 8-bit color to 5 bits first
and blends that with the 5-bit background; the port does the same (dither in the shader, fixed blend after). psx-spx
defines dithering as producing "the final 5bit R/G/B values"; Mednafen's `DrawSpan` and line code take `DitherLUT` to
15 bits before `PlotPixel` blends, the MiSTer PlayStation 1 core (`gpu_pixelpipeline.vhd`) dithers and zeroes the low 3 bits in
stage 5 and blends in stage 6, and Avocado dithers before `PSXColor::blend`. Redux's software GPU (`applyShadeDither`)
blends the 8-bit color with the background shifted to 8 bits and dithers the sum; its hardware checked raster tests
never combine dither with semi-transparency. At command 260838 each order fits all 12600 pixels it draws (port and
Redux), 3931 of them differ. Per channel the two orders differ by at most one 5-bit step, so `gpudump compare` also
prints `over_step` (pixels with a channel more than one step apart) and `gpudump bisect --over-step` counts only
those: the port's battle dump in Redux's player has 84 vsyncs that differ and 0 over one step.

Open (decided by measurement): the check-mask count, sample-copy cost per frame.

## 7. Overlays

8 code overlays (`data0000.bin`-`data0007.bin`, DATA.BIN entries 0-7) share one window on the PS1, 80117790-80125360
(the largest file, 0xDBD0 bytes, plus bss). The combined IDB places overlay i at 80117790 + (i+1) * 0x800000 with its
own names, so every overlay function and item has a name of its own. Each file begins with a `u32` id.

| Item | Design |
|---|---|
| Translation | Each overlay is its own unit, from its file in `build/disc`: its functions are host functions under their IDB names, its file bytes and bss a block in `smt_data` with its PS1 layout, pointer words as references to its own names. Two overlays never share an address |
| Loading | The game loads an overlay with `RequestDataBinFile` (file id 0-7, destination `OverlayWindow` read from the literal word at 80010308 by 8 call sites, slot) and gets `OnOverlayLoaded` (then `SetOverlaySlot`) when the read completes. On the host the cd service reads the file into `OverlayWindow`, a buffer of the window's size in `smt_data`. `OnOverlayLoaded` gets a native patch: copy overlay id's initial image into its block, zero its bss, make it current, then call the translated `SetOverlaySlot`. The initial image is a read-only copy of the block with the same relocations. The choice comes from the request's file id, not from the window's bytes |
| EXE references into the window | Measured (`ptr_window.txt`): 126, 95 code and 31 data, to 70 names `ovlX` in the window, each naming the overlay item `X` it means. asm2c binds each one to `X` at translation: the 95 calls go to one overlay function each (94 targets are a function start in exactly one overlay; `ovlBtGetFieldResult` resolves by name). Data: 17 table words, 16 to overlay 7's event commands (`evtCmdShowText`, ...; 3 of them resolve by name) and 1 to `BtStartEncount`, 10 accesses from `ptyStatus*` and `ptyOrder*` to `campExitAll` in the camp overlay, 4 to `OverlayWindow` and `startBssEnd` (the load buffer; crt0) |
| Wrong overlay | A bound call runs `X` whatever is loaded, where the PS1 would run other code; the game does not do that. Debug builds check at each bound call and access that `X`'s overlay is current and abort naming both |
| Stale data | On the PS1 loading an overlay resets its data from the file and destroys the previous one's. The host resets the loaded block from its image; the other blocks keep their bytes, so a pointer that outlives its overlay reads old data instead of another overlay's. Debug builds fill the replaced overlay's block with 0xFF so such a read shows |
| Return into a replaced overlay | A window function whose call path loads another overlay before it returns would continue in the new overlay's code on the PS1 and in its own translation on the host. asm2c lists such paths (from the window functions to `evtCmdLoadOverlay` and `RequestDataBinFile` with ids 0-7) at S3; expected none |

## 8. asm2c and the replay

asm2c is C# (.NET 11 file app, `tools/asm2c.cs`, published to `tools/bin`), adapted from p2's: it writes files only
(`c/*.c`, `functab.c`, `missing.c`, `report.tsv`), CMake compiles them as marked C ([Pointer model and memory](#3-pointer-model-and-memory)), as p2.

| Item | p2 (Allegrex, PSP) | SMT1 (R3000A) |
|---|---|---|
| Input | Split asm of the decomp repo, header prototypes | The EXE and overlay files from `build/disc`, plus an IDB export: functions, names with sizes and segments, prototypes, jump tables, operand symbols, overlay segments, struct types as C headers with plain pointer members, which the marker makes `__ptr32` |
| Function form | Header prototype, register locals | Each function under its IDB name with its IDB prototype: arguments and return as C types, stack arguments (5th word up) as parameters, calls through the callee's prototype; variadic calls pass 16 words. Register locals, `gp` a constant. Register saves are dropped; frame words are `u32` locals, or one addressable `u8 frame[]` when a frame address escapes ([Scratchpad, heap and stack](#36-scratchpad-heap-and-stack)). No sp argument, no ra, no thunks. A wrong prototype is fixed in the IDB. Names the host also defines (27, from `nm -D` of libc, libm, libstdc++, libgcc and SDL3, plus `main`) keep their C name and get the linker symbol `game.<name>` (`SMT_GAME_SYMBOL`, `include/compiler.h`); `main`, which C reserves, is the C identifier `game_main` |
| Memory | `__ptr32` marked C: `A2C_MEM(T, addr)` is `*(T *)(uptr)(u32)(addr)` | Same marking, symbols, no address map ([Pointer model and memory](#3-pointer-model-and-memory)). An operand the IDB names becomes `sym + off`; a load or store becomes `*(T *)((u8 *)(uptr)base + disp)` ([Pointer model and memory](#3-pointer-model-and-memory), memory access), so the displacement folds into the instruction |
| Data | Game C data compiled marked; the EBOOT data image loaded at its PSP address | One marked C block per IDB segment in `smt_data`: loaded bytes, a `.set` label per name, a `__ptr32` member initialized with `&sym` plus offset for each pointer word ([Pointer model and memory](#3-pointer-model-and-memory)). A word is a pointer when the IDB marks it as an offset or types it as a pointer, or when it is unmarked, untyped and its value is a named address; words in typed non-pointer items stay numbers. The export lists the unmarked words it turned into references in `report.tsv` for review. Jump tables stay numbers |
| Delay slots | Branch delay slots | Branch delay slots (the slot runs before the branch, the condition read first). Load delay slots: the survey found 0 load-use hazards, so loads take effect at once; asm2c checks each function and rejects one with a hazard |
| Arithmetic | | `add`/`addi`/`sub` translate as wrapping (an overflow would raise an exception the game does not handle); the report counts them. `div`/`divu` with R3000 results for a zero divisor and INT_MIN / -1. `lwl`/`lwr`/`swl`/`swr` pairs as unaligned access |
| Coprocessors | VFPU rejected | `cop2` (`mtc2`, `mfc2`, `ctc2`, `cfc2`, `lwc2`, `swc2`, commands) calls the gte unit, a write a command reads late after the command ([GTE unit](#21-gte-unit)); `cop0` and `syscall` only in replaced code, rejected elsewhere; `break` becomes a run-time failure naming the function |
| Indirect calls | Table lookup by game address | `jalr` and `jr` through a non-table register call the host function at that address (function pointer words hold host addresses); debug builds check the address first and abort on a miss. PS1 code address to host body and back go through dense `u32` tables (`FunctionIndex`, 0 = no function start): the EXE text by (address - start) / 4, the window by overlay the same way, host bodies by (host - start) / 16 (game code is built with `-falign-functions=16`). Measured (release, 3641 functions): 1.15 MB of tables (EXE 567 KB, overlays 224 KB, hosts 391 KB); the host check 1.4 ns against 13.3 ns for the sorted search, PS1 address to host 1.5 ns against 2.5 ns for a hash map. Debug (ASan, UBSan; host code is larger, so the host table is 2.2 MB): the host check 45 ns against 730 ns, PS1 address to host 41 ns against 173 ns. Used by the debug check, the replay's address map and services that take a PS1 code address. Release builds look nothing up. `jr` through a jump table becomes a `switch` over the IDB's table. `jr ra` returns |
| Rejected | As p2 | Unknown opcode, branch outside the function, `sp` written other than by `addiu sp, sp, imm` or a scratchpad switch, a register other than a0-a3, sp, gp read before every path sets it, a constant address the IDB does not name. Measured: 3641 functions, 3165 translated, 0 rejected |
| Replacements | `replace.tsv` | Kinds: `native` (a body in its service's unit, `src/card.cpp` and so on), `patch` (a marked body in `src/patch.c`), `exact` (a native the replay checks, [GTE unit](#21-gte-unit)), `drop` (never called). A listed function's native or patch body has the IDB prototype, so a call reaches it directly. `exports.txt` lists the replaced symbols, which `build link-game` keeps global so the native bodies win over the weak aborting ones in `game.o` |
| Call redirects | | `src/redirect.tsv`: caller, IDB address of a direct call in it, target, reason. The translation calls the target at that site only, with the callee's prototype (declared in `a2c_prototypes.h`, defined in `src/patch.c`); the rest of the caller and every other function translate as without the row. For a hook inside a function that stays translated, where a patch row would mean writing the whole caller. A row that names no direct call, or a target that is an IDB function, fails the translation; the report notes the site |

The replay is C++ and follows p2's: a forked child per vector, the pages it touches filled with 0x00 then 0xFF and
the read set written over them, other pages inaccessible; v0, v1, the write set and the 64 GTE registers out must match.
It links the same marked objects (one object library per game target, linked by both roots, as p2) and the same
`smt_data`. Vectors hold PS1 addresses, so the replay maps them through the segment table of the
export: a PS1 range (EXE segments, the window by the vector's overlay, heap from 80125800, stack, scratchpad) to its
host block at the same offset. Registers and read-set words whose value lies in a mapped range are mapped in, results
and the write set mapped back before the compare. A number that happens to look like an address is mapped too; the
replay counts the vectors that fail only because of that (row "Mapped words" below). Vectors with BIOS calls or io
accesses fail unless the call is a native replacement that consumes its recorded result.

asm2c as built:

| Item | Rule |
|---|---|
| Calls | A branch to another IDB function's start, or a fall-through past the end, is a tail call; a `jal` to a spot past only nops of a function calls that function; `main` is the C identifier `game_main` with the symbol `game.main` |
| Unset registers | A register no path sets before a read rejects PsyQ code and is a note in game code (`dngGetTurnToTarget` and 3 more read t0 or v1 on an impossible path) |
| Member access | A register points to a struct of `types.tsv` when a prototype parameter or return, a pointer field or a typed global it is loaded from says so; moves and adds of 0 keep the type, any other write drops it, and paths that disagree drop it. A load or store through such a register whose offset and width match a scalar field exactly (through nested structs and array elements) is `((S *)A2C_PTR(reg))->field`, a pointer field through `A2C_ADDR` and `A2C_PTR`; the rest keep `A2C_MEM`. Not in check builds. Each unit asserts the offset and size of the fields it uses. Measured: 8701 accesses, replay copies included |
| Constants | A constant that lands in a block is a host address, except an unnamed one in a register the function multiplies or divides by (libsnd `_SsVmSetSeqVol` multiplies by 0x80020009) |
| Replaced functions | Also translated under their own name into `c/replay_*.c`, which `replay-game.o` links in place of the native body, so replaced code is replayed too and counted apart; not `exact` ones, whose native body is replayed |
| Suspects | `proto_suspects.tsv`: where the asm disagrees with the IDB prototypes or reads a register no path sets, with a `known` column filled from `src/leftovers.tsv` (name, kind, reason; a row matching no suspect fails the translation, and the summary line counts the rows left unexplained). `void result` (a caller reads v0 of a void callee: the translation reads the v0 from before the call) stalled the battle (`BattleAttack` tests `BtAtk_Attack`'s result); all 8 were real and are fixed in the IDB. `unset return` (a path returns without setting v0) and `unset arg` (a call leaves an argument register unset) are 0: the 101 functions and 3 overlay window stubs whose result no caller reads (directly, returned on unchanged, or through the task, event, file and step table dispatchers, which overwrite v0) are void in the IDB, and 14 prototypes declared parameters that were result locals or missed one a wrapper passes on. `unset local` (a register read on a path that leaves it unset, 0 here and the caller's value on the PS1) lists the uninitialized result locals of switch defaults and equal positions; all are in `leftovers.tsv`. `unread param` lists the declared parameters a function reads, one row per function; it is not a finding |
| Threading | `--threading=src/threading.tsv`: each function of a row whose fix starts with "interrupt mask" becomes a wrapper (`smtMaskInterrupts`, the static body `NAME_masked`, `smtUnmaskInterrupts`); a replaced, unknown or variadic name is an error ([Threading](#4-threading)) |
| Tables | `table.c`: functions (game, IDB, overlay, flags, host, entry, name), blocks, jump table ranges, the prototype's void and 64-bit return flags |

Replay comparison rules:

| Item | Rule |
|---|---|
| Calls | `table.c` has a static `entryN(const u32 *w)` per function with a body: it calls the function through its prototype with a0-a3 and the words the caller stored at sp + 16 (from the vector's read set, mapped). It runs on a `GameThread`, so frame addresses fit 32 bits |
| Values | A function start maps to its host body, an address in a block to its host address; jump-table words stay PS1 code addresses |
| Packet tags | A written word, or v0, also matches as a tag: same top byte, low 24 bits those of the host address of `0x80000000 \| (expected & 0xFFFFFF)` ([GPU packet links](#34-gpu-packet-links)) |
| Results | v0 unless the IDB prototype returns void; v1 only for a 64-bit return |
| Locals | Writes in [stack low, entry sp) are ignored. Vblank and DMA callbacks run on libetc's interrupt stack inside `_intr_env` (800AEEAC-800AFE84), which the capture's stack low (801F8000) does not cover, so the replay uses that range's low end there. A vector that writes `spadSavedSp` ran callees on the scratchpad stack, a switch the translation drops ([Scratchpad, heap and stack](#36-scratchpad-heap-and-stack)): its scratchpad writes are ignored |
| GTE | The 64 registers are loaded from the vector before the call and compared after v0 in the bits the hardware holds: Redux keeps the whole word written to a halfword register (VZ0, IR0-3, OTZ, SZ0-3), whose top half is often stale stack bytes |
| Mapped words | A failing vector is rerun with mapped words left as their PS1 values: the read word where memory first differs, each word alone (up to 64), each read chunk's mapped words, each mapped value held by more than one word. Retried classes: memory, v0, v1, GTE register, access outside the vector's pages, host segfault, `a2cCheckFunc`, `a2cBadJump`. A pass makes it an address-map false positive. Such words are uninitialized stack words or heap garbage holding an old address (for example `gfxSetupPolyG4Task`, `winGradBoxCreate`), never a number the game uses |
| Pages | The child protects the `smt_data` section by whole pages and opens the pages the vector touches, the guest stack and the scratchpad. The first block (the scratchpad) is page aligned (`SMT_GAME_DATA_PAGE`), so the section starts on a page and every block's pages are the same in every build; the other blocks stay packed at 16 bytes because code reads across block ends (aligning them all broke 1237 vectors). Before, the scratchpad shared the page before the section's first whole page, which was never opened: a stack argument read through a scratchpad sp came out 0, so the pass count of `GsTMDfastTG3LFG`/`TG4LFG` and `hudDrawEncounterBar` followed the build's code size |
| RAM mirrors | Read chunks past 2 MiB (802xxxxx) get no host bytes: they are kernel RAM, which the port has not. The replay skips them; the `hudSetInfoPanelLayout` vectors that read them fail on the 6 position and speed bytes the port keeps |
| Runs | `replay -j N`: N shard processes, one forked child per vector, joined into `results.tsv` and `functions.tsv`; three groups printed (translated, replaced without a body, exact natives); exit 0 only when every judged translated and exact vector passes or fails only through the address map; ctest `replay` in the release preset |

### 8.1 English patch

One executable runs the Japanese disc and the English patch disc (the fan translation, its EXE, DATA.BIN and the
patch file `enpatch.bin`, extracted by `build disc`). The text follows the disc: DATA.BIN differs between the discs,
so a language the disc lacks is not possible. At start `isEnglishDisc` reads the EXE word at 80010840 (0x8000 on the
English disc) and sets `smtEnglishText` (`a2c.h`); `language.text` only logs a warning when it names the other
language. A build without `SMT_DISC_EN` fails startup on the English disc.

| Item | Rule |
|---|---|
| Inputs | `SMT_DISC_EN` (default the work data English disc when it holds `enpatch.bin`; empty: no English) passes the disc and `src/enpatch.tsv` to `data write` and `asm2c translate --english` |
| Code | A function whose English words differ, after the patch's install stores, is translated again as `F_en`; the Japanese `F` starts with `if (smtEnglishText) return F_en(...)`, so callers, function pointers, the table and the replay keep one symbol per IDB function. A replaced function (patch, native) handles English in its own body |
| Entry jumps | A function whose English code is `j patchfn` at entry calls the patch function directly (no `F_en`); the patch function takes the game function's IDB prototype (asm2c throws otherwise) and is named `enF` |
| Patch functions | Translated under their `enpatch.tsv` names in segment `enpatch`; constants inside the patch block resolve to `smtData_enpatch` |
| Clobbers | The patch is GCC output with `-fipa-ra`: it keeps values in caller-saved registers across its own and game calls. The English game measures per function the caller-saved registers it writes, with its callees, and a call clobbers only those. The Japanese game keeps the full set |
| `enpatch.tsv` | `function` (start, end, name, view, then the prototype as `prototypes.tsv` gives it), `patch` (the same with a body in `src/patch.c`: `enPatchStart`), `table` (jump table, its `jr`, count), `install` (a straight-line patch function, or a start and end inside one, whose stores into EXE code asm2c applies before comparing words; calls in it are skipped, so each called installer has its own row), `call` (an indirect call site and its prototype), `redirect` (an English call site to another function, like `src/redirect.tsv`), `leftover` (an explained English suspect) |
| Data | Block `enpatch` (image `smtImage_enpatch`, pointer words found by value) at the patch's PS1 range, which lies in the Japanese heap. It is linked last: the host keeps vars, heap and stack contiguous as on the PS1. The replay maps neither the block nor its functions |
| Data differences | None in the executable: `fillGameData` fills the blocks and overlay images from the disc in use, so the English disc gives the English bytes. The one English pointer word that differs (data0007 `evtTypeLines`+ac) is in `smtTable_englishFixups` (`data_fill.c`) |
| Load | `fileProcessRleTimPack_en` copies the patch file to 801281B8, which names `enPatchStart`'s code on the host: a redirect sends the copy to `enLoadPatchFile`, which writes the block. `enPatchStart` copies the decrypted image over the block, then runs `enPatchInit` (installs). `InitGame` ends with the English tail, `memAlloc` of the size at 80010840 |
| Overlays | `OnOverlayLoaded` resets the overlay block from its filled image and returns `enOnOverlayLoaded(id)` |
| Movie subtitles | Native `movPlay` does what the patch's hooks (8012926C at movOpen, 8012B364 at the slice LoadImage, 801283E8 at movClose) do, from the patch's data: the line table at block offset 341C picked by the file name's fifth character (OP01, OP02_A, G_OVER00), widths at 34AC, shades at 78D8, the 12x12 glyphs of the English font read from VRAM 896,256. The lines are drawn into each decoded 24-bit frame whose index lies in a line's range, so they scale and sit in the movie picture as the PS1 shows them. `language.subtitles` |
| Open | Blob prototypes come from `enpatch.tsv`, not the IDB ([Decided](#12-decided)) |

## 9. Function vectors in PCSX-Redux

In `~/src/pcsx-redux`, branch `smt-trace` (local, never pushed), next to the function entry tracing of commit
fbf5e8349 (`FuncTrace::checkBranch` in `src/core/psxinterpreter.cc`, `src/core/functrace.cc`). Mirrors
`~/.local/state/p2-decomp-work/handoffs/function-vectors.md` (PPSSPP):

| Item | Design |
|---|---|
| Where | Interpreter only (`src/core/funcvectors.cc`). At a branch whose target is a listed function start (FuncTrace's entry rule, keyed by start and the FNV-1a of its first 32 code bytes, which tells the overlays apart); BIOS ROM starts are not captured |
| In | r0-r31, lo, hi; the 64 GTE data and control registers; the overlay id (the `u32` at 80117790) |
| Memory | Byte read set (value at the first access, when it is a read) and write set (value at return) through hooks in `Memory::read8/16/32` (data reads) and `write8/16/32`, RAM and scratchpad only |
| Out | r0-r31, lo, hi, the GTE registers, the write set |
| End | A branch to the entry `ra` with `sp` back at its entry value; dropped when `sp` rises above it in the same region (RAM or scratchpad), counted as left without return. Captures nest to depth 32 per context; one over 1 MiB of read and write set is abandoned |
| Interrupts | Exception handler code (from `exception()` to `rfe`) has its own capture stack, so vblank callbacks and library interrupt code get vectors of their own; its accesses never reach the main stack's captures, which count the exception as an interrupt or a syscall |
| Io and BIOS | Io register accesses are counted; calls through A0/B0/C0 are recorded with t1, a0-a3 and v0 at return. A capture that ran driver code is flagged |
| Stack | Writes in [stack low, entry `sp`) are locals, not outputs (p2's rule); stack low is 801F8000 for the main stack (heap end) and 1F800000 when the entry `sp` is in the scratchpad. Reads of locals before a write stay in the read set |
| Dedup, limit | FNV-1a over a0-a3, gp, sp, the GTE registers for calls into the PsyQ block (8006DEAC-8009E6C8), then (address, value) of each first read in program order; at most 16 vectors per start and code hash |
| Output | gzip JSON Lines, one file per driver item (title, newgame, field_map, field_dungeon, event, battle), `vectors.jsonl.gz` in the run directory, plus `vectors.tsv` with per-function counts (entries, opened, returned, left, duplicates, kept, flags, check results). Fields in Redux's `docs/smt-trace.md`. `asm2c check` packs them into `vectors.bin` (p2's layout with R3000 fields) at S3 |
| Proof | Each kept vector without io accesses or syscalls is replayed at once on the game's own code through `RunUntil` (no interrupts, no counters): read set written over memory, registers restored, run to the entry `ra` at the entry `sp`; v0, v1, s0-s7, gp, sp, fp, the GTE registers and the write set compared, plus writes outside the write set; then memory and the CPU are put back. The result is the vector's `check` field. |

## 10. Toolchain and libraries

| Item | Version, place | Use |
|---|---|---|
| clang, lld, compiler-rt | 23, `/usr/bin/clang-23` | Compiler, ASan, UBSan, TSan |
| llvm-23-dev | `llvm-config-23`, `libclang-cpp.so.23.1`, `PassPlugin.h` | Builds `ptr32_mark` and `ptr32-lower.so` at configure; the pass loads only into the same LLVM major |
| C++ library | libstdc++ 14 (`-std=c++2c`) | `std::jthread`, `std::span`, `std::print` |
| CMake, Ninja | 4.5.1 in `tools/cmake` (by `tools/setup.cs`), system ninja | Build |
| .NET | 11 SDK, `~/.dotnet` | `setup.cs`, `build.cs`, `ptr32cc.cs`, asm2c; NativeAOT into `tools/bin` |
| SDL3 | 3.4.16, static, `tools/sdl3` (by `tools/setup.cs`) | Window, input, audio streams, GPU |
| Mesa dzn | `~/.local/opt/mesa-dzn` | Vulkan for SDL GPU under WSL (non-conformant, testing only) |
| SDL_shadercross | pinned commit, build time | HLSL to SPIR-V, DXIL, MSL |
| doctest | 2.4.12, fetched at configure | Unit tests |
| llvm-mingw | 20261117 | Windows x86-64 |

## 11. Build and checks

CMake presets `linux64-debug` (ASan, UBSan, bounds), `linux64-tsan`, `linux64-release`; 4 jobs. `-Wall -Wextra
-Werror`, `-fno-pie`, `-no-pie -Wl,--image-base=0x50000000` ([Pointer model and memory](#3-pointer-model-and-memory)), `-Wl,--no-undefined`, clang-tidy when
installed. Debug adds `-fno-sanitize-recover=all`,
`_GLIBCXX_ASSERTIONS`, `-ftrivial-auto-var-init=pattern`; release `-O2`, `_FORTIFY_SOURCE=3`.

Marked C targets come from `add_game_objects` (launcher `ptr32cc`, [Pointer model and memory](#3-pointer-model-and-memory)); `ptr32_mark` and `ptr32-lower.so` are
built into `build/<preset>/ptr32` at configure.

ctest runs the unit tests (config; memory: section placement, game addresses, packet links; vblank; ptr32: a marked
unit's layout, pointer initializers, links and function pointers, plus `ptr32-narrow` and the sanitizer test of the
preset, `ptr32-asan` or `ptr32-tsan`) and the boot test (`kichijoji --headless --frames=120`: 120 frames, 240 vblanks,
none dropped, the vblank handler's count checked each frame), spu and audio ([SPU service](#22-spu-service)), `title-frame` and
`title-audio` against Redux.

## 12. Decided

| Question | Decision |
|---|---|
| Pointer model | Host symbols, no address map; 32-bit pointers to game data in one section below 4 GiB and under 16 MiB ([Pointer model and memory](#3-pointer-model-and-memory)) |
| Pointer type | clang `__ptr32 __uptr` through p2's pipeline (launcher, marker, `ptr32-lower` with its initializer lowering, narrowing check and sanitizer widening), copied, not a separate scheme |
| Game code language | C, marked: asm2c output, generated data, struct headers. Native components C++ with `GameAddr` |
| Packet links | Low 24 bits of a host address; only the native `DrawOTag` follows them ([GPU packet links](#34-gpu-packet-links)) |
| Overlays | Own symbols and data block per overlay; EXE references bound by name; switch on the load request's file id ([Overlays](#7-overlays)) |
| Interrupts | Vblank handlers on a host thread beside game code; game memory handlers and slots hold an interrupt mask that critical sections and the functions in `threading.tsv` take; no lock serializes game code. Headless vblanks run only at the game thread's runtime waits |
| Translation unit of work | Whole functions under their IDB names and prototypes; frames as C locals on game threads whose stacks lie below 4 GiB; no sp argument |
| GTE | Integer math unit matching Redux bit for bit, called by translated libgs and libgte and by 20 exact libgte natives; write-to-use latency applied statically by asm2c; no float path ([GTE unit](#21-gte-unit)) |
| GPU level | libgpu hardware entries; game packets are the interface |
| Sound level | libspu native, libsnd translated |
| CD level | libds/libcd; reads complete at once, no CD thread |
| Movies | Game level (`movPlay`); native MDEC and XA decoders on the CPU, matching Redux exactly; paced by the stream rate from the XA interleave on the spu output clock ([Movies](#23-movies)) |
| Reads past the top of RAM | Reproduce the PS1 value: a patch returns the kernel RAM bytes the 2 MiB wrap reaches, measured on 2 MB Redux runs ([Scratchpad, heap and stack](#36-scratchpad-heap-and-stack)) |
| English patch prototypes | `src/enpatch.tsv` holds the patch functions' names and prototypes, not the IDB, so a playable build comes first; the rule that the IDB is the record applies again when they move into an IDB (user, 2026-12-04) |
