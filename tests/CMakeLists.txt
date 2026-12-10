# Every test. Labels: unit (test programs and static checks), game (runs kichijoji), data (needs Redux data under
# ~/.local/state/smt-decomp-work, registered only when it exists), crash (fatal and startup errors), slow (replay,
# phases and the value sweeps). `ctest -L unit` is the quick loop.
# Tests run in the build folder and their programs are written there, as the Windows tests copy them from it.
set(game_env "ASAN_OPTIONS=detect_leaks=0;TSAN_OPTIONS=halt_on_error=1")

# add_labeled_test(NAME LABELS COMMAND...)
function(add_labeled_test name labels)
    add_test(NAME ${name} COMMAND ${ARGN} WORKING_DIRECTORY "${CMAKE_BINARY_DIR}")
    list(FILTER labels EXCLUDE REGEX "^$")
    set_tests_properties(${name} PROPERTIES LABELS "${labels}")
endfunction()

# add_game_test(NAME SCRIPT TIMEOUT LABELS -DKEY=VALUE...): runs tests/SCRIPT.cmake with SMT1, the arguments and OUT
# (the test's own folder). LABELS are added to game.
function(add_game_test name script timeout labels)
    add_labeled_test(${name} "game;${labels}" "${CMAKE_COMMAND}" -DSMT1=$<TARGET_FILE:kichijoji> ${ARGN}
        "-DOUT=${CMAKE_BINARY_DIR}/${name}" -P "${CMAKE_CURRENT_SOURCE_DIR}/${script}.cmake")
    set_tests_properties(${name} PROPERTIES TIMEOUT ${timeout} ENVIRONMENT "${game_env}")
endfunction()

# Test programs.
add_library(doctest-main OBJECT doctest_main.cpp)
target_include_directories(doctest-main SYSTEM PRIVATE "${doctest_dir}")
target_link_libraries(doctest-main PRIVATE core)
target_compile_definitions(doctest-main PRIVATE SMT_DISC_DIR="${SMT_DISC_DIR}")
# Tests of units with native bodies link those objects; the rest get the game archive's aborting ones.
set(unit_tests audio card cd config disc_file disc_image display font functions gpudump gte memory movie options pad redraw refresh renderer requirements scrub settings setup shaders spu update vblank vcdiff)
foreach(name ${unit_tests})
    add_executable(${name}-test ${name}.cpp $<TARGET_OBJECTS:doctest-main>)
    target_include_directories(${name}-test SYSTEM PRIVATE "${doctest_dir}")
    if(name MATCHES "^(audio|card|cd|gpudump|movie|options|pad|redraw|renderer|setup)$")
        target_link_libraries(${name}-test PRIVATE services libc-natives)
    endif()
    # Translated code issues GTE commands to the GTE unit.
    target_link_libraries(${name}-test PRIVATE exact-natives core game)
    set_target_properties(${name}-test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
    add_labeled_test(${name} unit ${name}-test)
endforeach()
# Temporary files go to the build folder, so presets testing at once do not share them.
file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/tmp")
set_property(TEST ${unit_tests} APPEND PROPERTY ENVIRONMENT "TMPDIR=${CMAKE_BINARY_DIR}/tmp")
target_compile_definitions(movie-test PRIVATE SMT_DISC_DIR="${SMT_DISC_DIR}")
target_link_libraries(update-test PRIVATE monocypher)
if(EXISTS "${SMT_DISC_IMAGE}" AND EXISTS "${SMT_ENGLISH_PATCH}")
    target_compile_definitions(vcdiff-test PRIVATE SMT_DISC_IMAGE="${SMT_DISC_IMAGE}" SMT_ENGLISH_PATCH="${SMT_ENGLISH_PATCH}")
endif()
target_compile_definitions(disc_image-test PRIVATE SMT_DISC="${SMT_DISC}")
if(EXISTS "${SMT_DISC_IMAGE}")
    target_compile_definitions(disc_file-test PRIVATE SMT_DISC_IMAGE="${SMT_DISC_IMAGE}")
    target_compile_definitions(disc_image-test PRIVATE SMT_DISC_IMAGE="${SMT_DISC_IMAGE}")
endif()
if(EXISTS "${SMT_ENGLISH_PATCH}" AND SMT_DISC_EN)
    target_compile_definitions(disc_image-test PRIVATE SMT_ENGLISH_PATCH="${SMT_ENGLISH_PATCH}" SMT_DISC_EN="${SMT_DISC_EN}")
endif()
# The shader test embeds the compiled shaders.
target_compile_options(shaders-test PRIVATE "--embed-dir=${shader_dir}" -Wno-c23-extensions)
set_property(SOURCE shaders.cpp APPEND PROPERTY OBJECT_DEPENDS ${shaders})
# The libspu natives run on the test's own Spu (spu-test defines getSpu).
target_sources(spu-test PRIVATE "${CMAKE_SOURCE_DIR}/src/spu.cpp")
target_compile_options(spu-test PRIVATE -falign-functions=16)
# The Vulkan driver leaks per device; LeakSanitizer sees no frames of ours.
set_property(TEST renderer gpudump setup APPEND PROPERTY ENVIRONMENT
    "ASAN_OPTIONS=detect_leaks=0;TSAN_OPTIONS=suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tsan.supp")
add_game_objects(ptr32-game ptr32_game.c)
add_executable(ptr32-test ptr32.cpp $<TARGET_OBJECTS:ptr32-game>)
target_include_directories(ptr32-test SYSTEM PRIVATE "${doctest_dir}")
target_link_libraries(ptr32-test PRIVATE exact-natives core game)
set_target_properties(ptr32-test PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}")
add_labeled_test(ptr32 unit ptr32-test)
# A marked access is checked by the sanitizer of the preset, and a high pointer stored in a 32-bit one aborts.
# (Windows without dynamicbase gives the main thread a stack below 4 GiB: nothing to catch.)
if(NOT WIN32)
    add_labeled_test(ptr32-narrow unit ptr32-test narrow)
    set_tests_properties(ptr32-narrow PROPERTIES PASS_REGULAR_EXPRESSION "smtPtr32Narrow: high pointer")
endif()
if(SMT_SANITIZER MATCHES "address")
    add_labeled_test(ptr32-asan unit ptr32-test overflow)
    set_tests_properties(ptr32-asan PROPERTIES PASS_REGULAR_EXPRESSION "global-buffer-overflow")
elseif(SMT_SANITIZER MATCHES "thread")
    add_labeled_test(ptr32-tsan unit ptr32-test race)
    set_tests_properties(ptr32-tsan PROPERTIES PASS_REGULAR_EXPRESSION "data race")
endif()

# Static checks.
# Every FIX_BUG id is in src/bugs.tsv; registry ids without a fix are listed (docs/bugs.md).
add_labeled_test(bug-registry unit "${CMAKE_COMMAND}" -DMODE=check "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
    -P "${CMAKE_SOURCE_DIR}/cmake/bugs.cmake")
if(WIN32)
    # Every game object of the archive is in the linked executable.
    add_labeled_test(link-whole-archive unit "${CMAKE_COMMAND}" "-DAR=${CMAKE_SOURCE_DIR}/tools/llvm-mingw/bin/llvm-ar"
        "-DARCHIVE=${CMAKE_BINARY_DIR}/game.a" "-DMAP=${CMAKE_BINARY_DIR}/kichijoji.map" -P "${CMAKE_CURRENT_SOURCE_DIR}/whole_archive.cmake")
else()
    # The game data after the startup fill against the disc files and the IDB's pointer targets.
    add_labeled_test(data unit "${CMAKE_COMMAND}" -DSMT1=$<TARGET_FILE:kichijoji> "-DDATA=${SMT_TOOLS}/data" "-DEXPORT=${SMT_EXPORT}"
        "-DDISC=${SMT_DISC}" "-DOUT=${CMAKE_BINARY_DIR}/data-dump.bin" -P "${CMAKE_CURRENT_SOURCE_DIR}/data.cmake")
endif()

# Runs InitGame and 600 GameLoop frames headless.
add_labeled_test(boot game kichijoji --headless --frames=600)
set_tests_properties(boot PROPERTIES TIMEOUT 120 PASS_REGULAR_EXPRESSION "frames 600"
    FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error" ENVIRONMENT "${game_env}")

# A battle with vblanks on the host clock, beside the game thread: the tsan preset's race check.
add_labeled_test(boot-timer game kichijoji --headless --timer-vblanks "--script=${CMAKE_SOURCE_DIR}/driver/scripts/bench/battle.txt")
set_tests_properties(boot-timer PROPERTIES TIMEOUT 300 FAIL_REGULAR_EXPRESSION "Sanitizer|runtime error"
    ENVIRONMENT "${game_env}")

# Game runs without Redux data.
#             name               script          timeout labels
# The options screen's port pages: a value changed in the menu equals the command line, DEFAULTS restores a page, the
# settings file is written on close.
add_game_test(options-apply      options         600     "")
# One id of each sweep kind (driver/scripts/sweeps), ids that ran clean in the full sweeps (boss 13 with the party
# a player brings), Rag's trades on both discs, an expert talk, and caller paths to a code_t target (5:3 a stock demon
# and partner, 13:45 three stock demons).
set(sweep_cases "camp=1:0,camp=2:1,sysmenu=2,menu=17:0,menu=5:1,event=0:0,event=5:3,event=13:45,talk=32:0,warp=0,map2d=0,branch=32:7:1,branch=1:14:n,branch=23:0:y,branch=16:63:y,branch=32:28:y,branch=38:72:y,rooms=0,rooms=13,rooms=26,battle=3,fusion=3,saveload=0,savescreen=0,boss=13,shop=24:38:8899:181,rag=0,talk=32:21=play.difficulty=expert,campitem=187,battleitem=187,battleitem=196")
# The English cases run the game on the English disc, so they need the whole disc, not only enpatch.bin.
if(EXISTS "${SMT_DISC_EN}/manifest.tsv")
    string(APPEND sweep_cases ",shop=24:39:8499:182=disc=${SMT_DISC_EN},rag=0=disc=${SMT_DISC_EN}")
endif()
# 33 runs in a row: the ASan build takes 391 s on CI, 5.6 times the release build, and one run went past 600 s.
add_game_test(sweeps             sweeps          1200    data "-DTEMPLATES=${PROJECT_SOURCE_DIR}/driver/scripts/sweeps"
    "-DCASES=${sweep_cases}")
add_game_test(movement-speed     movement_speed  1200    slow
    "-DDUNGEON_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/walk_dungeon.txt"
    "-DMAP_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/walk_map.txt")
# Frame interpolation draws an image between two walking frames in the dungeon and on the 2D map, none when off.
add_game_test(interpolation      interpolation   600     ""
    "-DDUNGEON_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/walk_dungeon.txt"
    "-DMAP_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/walk_map.txt")
# Widescreen black sides beside the antique shop's picture over the 3D.
add_game_test(wide-shop          wide_shop       300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/shop_antique.txt")
# The 2D map's fade out darkens the wide sides with the middle.
add_game_test(wide-fade          wide_fade       300     ""
    "-DPNGCOUNT=${SMT_TOOLS}/pngcount" "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/walk_map.txt")
# The dream hall's haze keeps its 4:3 place at 16:9, the sides without frame art gray.
add_game_test(wide-haze          wide_haze       300     ""
    "-DPNGCOUNT=${SMT_TOOLS}/pngcount" "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/dream_panel.txt")
# Images between frames cover the wide edges through the dungeon's turns and steps at 16:9 and 21:9.
add_game_test(interpolation-coverage interpolation_coverage 600 ""
    "-DPNGCOUNT=${SMT_TOOLS}/pngcount" "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/walk_dungeon.txt")
# Standing still in the dungeon, the images between frames show the frames' walls.
add_game_test(interpolation-still interpolation_still 300 ""
    "-DPNGCOUNT=${SMT_TOOLS}/pngcount" "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/field_dungeon.txt")
# The hero-alone loss at each value.
add_game_test(retry-battle       retry_battle    1200    slow
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/battle_retry.txt" "-DDISC_EN=${SMT_DISC_EN}")
# The four name entries on both discs with play.default_names off (empty) and on (the default names).
add_game_test(default-names      names           900     slow "-DDISC_EN=${SMT_DISC_EN}")
# A battle and an encounter walk at each value.
add_game_test(difficulty         difficulty      1200    slow
    "-DBATTLE_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/difficulty_battle.txt"
    "-DEXPERT_BATTLE_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/difficulty_battle_expert.txt"
    "-DWALK_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/difficulty_walk.txt")
# Save and load in six scenes and from the title, and the refusals.
add_game_test(save-state         save_state      1200    "")
# The window close asks in the game, Alt+Enter switches the screen mode and keeps it, the title menu's CONFIG and QUIT
# GAME and the system menu's QUIT GAME.
add_game_test(window             window          600     "")
# Render settings changed every few frames while the window presents.
set(SMT_STRESS_VIDEO "offscreen" CACHE STRING "SDL video driver of the settings-stress and device-lost windows")
# The window tests' --hang-seconds. With lavapipe on two CPUs and another test running, one pipeline build or 8x frame
# holds the game or window thread for up to 15 s (sanitizer build), past the default 10.
set(window_hang_seconds 60)
# One window test at a time, so lavapipe's threads do not share the CPUs with another's.
set(window_lock "RESOURCE_LOCK;lavapipe")
# The ASan build takes 352 s on two CPUs here; CI runners are 1.4 to 1.75 times slower.
add_game_test(settings-stress    settings_stress 1200    "" "-DVIDEO=${SMT_STRESS_VIDEO}" "-DHANG_SECONDS=${window_hang_seconds}")
set_tests_properties(settings-stress PROPERTIES ${window_lock})
set_property(TEST settings-stress APPEND PROPERTY ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tsan.supp")
# The GPU device lost three times in the dungeon and on the 2D map, headless and in a window.
add_game_test(device-lost        device_lost     900     "" "-DVIDEO=${SMT_STRESS_VIDEO}" "-DHANG_SECONDS=${window_hang_seconds}")
set_tests_properties(device-lost PROPERTIES ${window_lock})
set_property(TEST device-lost APPEND PROPERTY ENVIRONMENT "TSAN_OPTIONS=halt_on_error=1:suppressions=${CMAKE_CURRENT_SOURCE_DIR}/tsan.supp")
# A room change writes, AUTO loads it, events and battles wait, damaged refused, original off.
add_game_test(autosave           autosave        1200    "")
# A new game saves to a missing card file (formatted by the game), then loads the save from the title.
add_game_test(save-load          save_load       600     "")
# The system menu's QUIT writes the suspend file and the title's CONTINUE resumes it, Japanese and English discs.
if(EXISTS "${SMT_DISC_EN}/manifest.tsv")
    add_game_test(suspend        suspend         600     "" "-DDISC=${SMT_DISC_EN}")
else()
    add_game_test(suspend        suspend         600     "")
endif()
# The dream hall hides the HUD with an info panel layout read past its table, at stack bytes no run has measured.
add_game_test(dream-panel        dream_panel     600     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/dream_panel.txt")

# Game bugs fixed in patch.c that crash the port: each script reaches the bug's site and must finish.
# An event item after a game over waits for the title and a new game.
add_game_test(game-over-event    script_done     600     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/game_over_event.txt" "-DARGS=--play.difficulty=easy" "-DREJECT=event 13 28 (bad|stuck)")
# An event item while a chest's message is open waits for the message to close before it changes the scene.
add_game_test(chest-talk-event   script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/chest_talk_event.txt" "-DREJECT=event 24 21 (bad|stuck)")
add_game_test(bug-pic-rgb        script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/pic_rgb_no_work.txt")
add_game_test(bug-floor-text     script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/floor_text.txt")
if(EXISTS "${SMT_DISC_EN}/manifest.tsv")
    add_game_test(bug-floor-text-en script_done  300     ""
        "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/floor_text.txt" "-DDISC=${SMT_DISC_EN}")
endif()
add_game_test(bug-party-text     script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/party_text.txt")
add_game_test(bug-chest-text     script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/chest_text.txt")
add_game_test(bug-scroll-past-end script_done    300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/scroll_past_end.txt")
add_game_test(bug-menu-items     script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/menu_items_null.txt" "-DARGS=--preset=original")
add_game_test(bug-camp-overlay    script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/camp_overlay.txt" "-DREJECT=- ovl 0 slot")
add_game_test(bug-camp-warp      script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/camp_warp.txt")
add_game_test(bug-terminal-save  script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/terminal_save.txt")
add_game_test(bug-sell-list-long script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/sell_list_long.txt" "-DARGS=--preset=original")
add_game_test(driver-event-stock script_done    300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/event_stock_full.txt" "-DARGS=--preset=original" "-DREJECT=reached=-1")
add_game_test(driver-event-push-back script_done 300  ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/event_push_back.txt" "-DREJECT=- state .* y=64 ")
add_game_test(bug-menu-28-2    script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/menu_28_2.txt")
add_game_test(bug-menu-24-20   script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/menu_24_20.txt")
add_game_test(wide-packets     script_done     300     ""
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/bugs/wide_packets.txt" "-DARGS=--render.widescreen=16:9")

# Rumble: events in order and strengths, off and on equal. EXPECT50 is the same events at 50% strength.
set(shake "shake level=90 low=44236 high=22118 ms=400")
set(shake50 "shake level=90 low=22118 high=11059 ms=400")
add_game_test(rumble-shake       rumble          1200    slow
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/rumble_event.txt"
    "-DEXPECT=${shake}|${shake}|${shake}|${shake}|${shake}|${shake}"
    "-DEXPECT50=${shake50}|${shake50}|${shake50}|${shake50}|${shake50}|${shake50}" -DEXACT=ON)
add_game_test(rumble-boss        rumble          1200    slow
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/rumble_boss.txt"
    "-DEXPECT=party_hit level=38 low=7782 high=12451 ms=150|party_hit level=37 low=7577 high=12124 ms=150|party_hit level=36 low=7372 high=11796 ms=150|hero_damage level=100 low=36864 high=45056 ms=200"
    "-DEXPECT50=party_hit level=38 low=3891 high=6225 ms=150|party_hit level=37 low=3788 high=6062 ms=150|party_hit level=36 low=3686 high=5898 ms=150|hero_damage level=100 low=18432 high=22528 ms=200"
    -DEXACT=ON)
add_game_test(rumble-critical    rumble          1200    slow
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/rumble_critical.txt"
    "-DEXPECT=critical level=100 low=65535 high=65535 ms=300" -DEXACT=OFF)
add_game_test(rumble-demon-death rumble          1200    slow
    "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/battle.txt"
    "-DEXPECT=demon_death level=100 low=45056 high=12288 ms=400"
    "-DEXPECT50=demon_death level=100 low=22528 high=6144 ms=400" -DEXACT=ON)

# Fatal errors: each fault kind ends with exit code 3 and a crash report; startup errors end with code 1 and a message.
if(SMT_CRASH_TEST)
    set(crash_kinds segv abort fpe trap terminate badread badwrite hang reportfault overrun nullread)
    if(NOT WIN32)
        list(APPEND crash_kinds gotwrite hang-jit)
    endif()
    foreach(kind ${crash_kinds})
        add_game_test(crash-${kind} crash 120 crash -DKIND=${kind})
        set_tests_properties(crash-${kind} PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
    endforeach()
    # Hangs a headless run does not show: the game loop stops while audio vblanks go on, and the window loop stops. A
    # fault in a window under the driver exits after the report, with no message box to wait on.
    foreach(kind hang hang-window segv)
        add_game_test(crash-${kind}-in-window crash 120 crash -DKIND=${kind} -DWINDOW=ON "-DVIDEO=${SMT_STRESS_VIDEO}")
        set_tests_properties(crash-${kind}-in-window PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
    endforeach()
    # A null page access in a player run reads 0 and goes on; the headless crash-nullread above stops.
    add_game_test(null-access null_access 120 crash "-DVIDEO=${SMT_STRESS_VIDEO}" "-DHANG_SECONDS=${window_hang_seconds}")
    set_tests_properties(null-access PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0" ${window_lock})
    # A fault in a player run shows the crash screen, whose Restart loads the autosave.
    add_game_test(crash-screen crash_screen 180 crash "-DVIDEO=${SMT_STRESS_VIDEO}" "-DHANG_SECONDS=${window_hang_seconds}")
    set_tests_properties(crash-screen PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0" ${window_lock})
endif()
# Restart now in an update dialog during the opening movie ends the run, installs the release and starts it.
find_program(OPENSSL openssl)
if(SMT_CRASH_TEST AND NOT WIN32 AND OPENSSL)
    add_game_test(update-restart update_restart 180 "" "-DVIDEO=${SMT_STRESS_VIDEO}" -DDELAY=8)
    set_tests_properties(update-restart PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0" ${window_lock})
endif()
# Crash upload of a public release: a fault with a minidump, a terminate with an event, none when the player said no.
if(SMT_CRASH_TEST AND SMT_PUBLIC_RELEASE)
    foreach(case segv:ON terminate:ON segv:OFF)
        string(REPLACE ":" ";" parts ${case})
        list(GET parts 0 kind)
        list(GET parts 1 upload)
        add_game_test(crash-upload-${kind}-${upload} crash_upload 120 crash -DKIND=${kind} -DUPLOAD=${upload})
    endforeach()
endif()
# First-run setup from the disc image alone and with the English patch, into an empty disc folder.
if(EXISTS "${SMT_DISC_IMAGE}")
    add_game_test(setup-japanese setup 300 data "-DIMAGE=${SMT_DISC_IMAGE}")
    if(EXISTS "${SMT_ENGLISH_PATCH}" AND SMT_DISC_EN)
        add_game_test(setup-english setup 300 data "-DIMAGE=${SMT_DISC_IMAGE}" "-DPATCH=${SMT_ENGLISH_PATCH}")
    endif()
endif()
# The English patch's subtitle in the opening movie, none in the original preset. Needs the whole English disc, not
# only enpatch.bin.
if(EXISTS "${SMT_DISC_EN}/manifest.tsv")
    add_game_test(movie-subtitles movie_subtitles 300 data "-DFRAMEDIFF=${SMT_TOOLS}/framediff" "-DDISC=${SMT_DISC_EN}")
    add_game_test(english-fusion english_fusion 300 data "-DDISC=${SMT_DISC_EN}")
endif()
# AddressSanitizer: a short run ends with exit code 0 with the leak check on.
if(SMT_SANITIZER MATCHES "address")
    add_labeled_test(leak-check game $<TARGET_FILE:kichijoji> --headless --frames=20
        "--log-dir=${CMAKE_BINARY_DIR}/leak-check")
    set_tests_properties(leak-check PROPERTIES TIMEOUT 120 ENVIRONMENT "ASAN_OPTIONS=detect_leaks=1")
endif()
foreach(case no-disc missing-file interrupted log-folder)
    add_game_test(startup-${case} startup 60 crash -DCASE=${case})
    set_tests_properties(startup-${case} PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_leaks=0")
endforeach()

# Checks against Redux data.
# Every judged vector of a translated function passes, apart from address map and gte failures.
set(SMT_VECTORS "$ENV{HOME}/.local/state/smt-decomp-work/data/port/vectors/vectors.bin" CACHE FILEPATH
    "Packed Redux vectors (asm2c pack)")
if(EXISTS "${SMT_VECTORS}" AND NOT SMT_SANITIZER AND NOT WIN32)
    file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/replay-out")
    add_labeled_test(replay "data;slow" "${CMAKE_COMMAND}" -DREPLAY=$<TARGET_FILE:replay> -DJOBS=8 "-DVECTORS=${SMT_VECTORS}"
        "-DOUT=${CMAKE_BINARY_DIR}/replay-out" "-DBASELINE=${CMAKE_CURRENT_SOURCE_DIR}/replay-baseline.tsv"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/replay.cmake")
    set_tests_properties(replay PROPERTIES TIMEOUT 3600)
endif()

# The title screen's VRAM at frame 653 equals Redux's at its frame 615 (tools/bin/driver frame).
set(SMT_TITLE_FRAME "$ENV{HOME}/.local/state/smt-decomp-work/data/port/frames/title-615/vram-01.bin" CACHE FILEPATH
    "Redux VRAM of the title screen")
# Not in the Redux references: the title menu's added letters F J K Q V Z (title font cells 27-32, in VRAM from the
# title on) and the port's version text on the title (bottom rows of both buffers).
set(title_letters_rect "576,30,15,10")
set(title_version_rows "0,226,320,14/0,466,320,14")
if(EXISTS "${SMT_TITLE_FRAME}")
    add_game_test(title-frame frame 300 data "-DFRAMEDIFF=${SMT_TOOLS}/framediff"
        -DFRAME=653 "-DREFERENCE=${SMT_TITLE_FRAME}" -DRECT=0,240,320,240 -DMAX=0
        "-DSKIP=${title_letters_rect}/${title_version_rows}")
endif()

# A Redux GPU dump of the battle (battle.gpd) played by the renderer equals Redux's dump player at vsyncs 200 and 400
# and Redux's own VRAM at the end of the recording (vsync 600), at 1x and read back from 4x.
set(SMT_GPU_DUMPS "$ENV{HOME}/.local/state/smt-decomp-work/data/port/gpudump" CACHE PATH
    "battle.gpd and Redux's VRAM vram-V.bin at its vsyncs")
if(EXISTS "${SMT_GPU_DUMPS}/battle.gpd")
    foreach(scale 1 4)
        set(name gpudump-battle)
        if(scale GREATER 1)
            set(name gpudump-battle-${scale}x)
        endif()
        add_game_test(${name} gpudump 300 data "-DFRAMEDIFF=${SMT_TOOLS}/framediff"
            "-DDUMP=${SMT_GPU_DUMPS}/battle.gpd" -DFRAMES=200,400,600
            "-DREFERENCES=${SMT_GPU_DUMPS}/vram-200.bin,${SMT_GPU_DUMPS}/vram-400.bin,${SMT_GPU_DUMPS}/vram-600.bin"
            -DMAX=0 -DARGS=--render.internal_scale=${scale})
    endforeach()
endif()

# The title BGM's first 10 s against Redux's -wavdump, aligned by the BGM onset.
set(SMT_TITLE_AUDIO "$ENV{HOME}/.local/state/smt-decomp-work/data/port/audio/redux-title/redux.wav" CACHE FILEPATH
    "Redux audio of the boot to the title")
if(EXISTS "${SMT_TITLE_AUDIO}")
    add_game_test(title-audio audio 300 data "-DAUDIODIFF=${SMT_TOOLS}/audiodiff"
        -DFRAMES=1500 "-DREFERENCE=${SMT_TITLE_AUDIO}" -DREF_FROM=50.5 -DPORT_FROM=36.8 -DSECONDS=10 -DMAX=14)
endif()

# A Redux driver script reaches its phase at the expected port frame, and VRAM at port frame P equals
# Redux's at its frame R (offset per phase, CD reads take no frames here).
set(SMT_PHASES "$ENV{HOME}/.local/state/smt-decomp-work/data/port/phases/redux" CACHE PATH
    "Redux driver runs: script.txt and vram-site-R.bin per phase")
# ARGV6: VRAM rectangles framediff skips, X,Y,W,H separated by '/'.
function(add_phase_test name script result port_frames redux_frames max)
    set(dir "${SMT_PHASES}/${script}")
    if(NOT EXISTS "${dir}/script.txt")
        return()
    endif()
    list(TRANSFORM redux_frames PREPEND "${dir}/vram-site-")
    list(TRANSFORM redux_frames APPEND ".bin")
    list(JOIN port_frames "," port_frames)
    list(JOIN redux_frames "," redux_frames)
    set(skip "${title_letters_rect}")
    if(ARGV6)
        set(skip "${skip}/${ARGV6}")
    endif()
    add_game_test(${name} phase 600 "data;slow" "-DFRAMEDIFF=${SMT_TOOLS}/framediff"
        "-DSCRIPT=${dir}/script.txt" "-DRESULT=${result}" "-DFRAMES=${port_frames}" "-DREFERENCES=${redux_frames}"
        -DRECT=0,0,320,240 -DMAX=${max} "-DSKIP=${skip}")
endfunction()
# The title menu: entered at port frame 35 (Redux 114). Its animation and blink follow vsyncs, so the samples are the
# measured pairs where VRAM matches (offsets -90 and -98).
add_phase_test(phase-title title "title ok frames=335 entered=35 " "122;230;312" "220;320;410" 0 "${title_version_rows}")
# The dungeon corridor: entered at port frame 57 (Redux 199), offset -142.
add_phase_test(phase-dungeon field_dungeon "field 1 8 61 5 0 ok frames=957 entered=57 " "68;368;868" "210;510;1010" 0)
# The opening event: entered at port frame 61 (Redux 212), offset -151; the samples avoid the text cursor's blink.
add_phase_test(phase-event event "event 0 0 ok frames=962 entered=61 " "249;469;869" "400;620;1020" 0)
# A random encounter, offset -167 from the battle (Redux 312). The idle task steps rand once per frame and Redux spends
# 167 more frames in CD reads, so the enemy differs (port Gaki, Redux Jack Lantern). The comparison skips the enemy:
# its picture and name in both display buffers, its texture and CLUT row.
add_phase_test(phase-battle battle "battle 0 1 2 ok frames=743 entered=145 .*bstate=16 bresult=1 " "153;433"
    "320;600" 0 "136,16,48,112/136,256,48,112/24,136,184,16/24,376,184,16/896,16,48,80/0,482,16,1")
# The game's CONFIG page after the same pad presses in Redux (driver/scripts/options.txt): rows, values and cursor
# equal, the L1 and R1 marks in the heading box aside. Entered at port frame 35 (Redux 36), offset -136.
add_phase_test(phase-options options "options down right down down right up left ok frames=99 entered=35 .*page=0 row=2 value=1 "
    "1076;1126" "1212;1262" 0 "24,19,16,10/280,19,16,10/24,259,16,10/280,259,16,10")
# The 2D map in Shinjuku: entered at port frame 56 (Redux 191), offset -135. The encounter gauge (two rows per buffer)
# is skipped: Redux draws it into the other buffer than the port does, with the same packets.
add_phase_test(phase-fieldmap field_map "field 0 0 22 83 0 ok frames=956 entered=56 " "235;375;775;935"
    "370;510;910;1070" 0 "177,199,123,2/177,439,123,2")
# A new game: entered at port frame 53, offset -116. The dream face's pulse is out of phase at the last sample.
add_phase_test(phase-newgame newgame "newgame 2 ok frames=1270 entered=53 " "54;114;264;864" "170;230;380;980" 0
    "128,32,64,80/128,272,64,80")

if(EXISTS "${SMT_PHASES}/field_dungeon/script.txt")
    set(dungeon "${SMT_PHASES}/field_dungeon/script.txt")
    # The dungeon at 4x with sub-pixel geometry: the GTE's SXY stores reach the polygons the renderer draws.
    add_labeled_test(subpixel-dungeon "game;data" kichijoji --headless "--script=${dungeon}" --frames=120
        --render.internal_scale=4 --render.geometry_precision=subpixel)
    set_tests_properties(subpixel-dungeon PROPERTIES PASS_REGULAR_EXPRESSION "polygon vertices, [1-9][0-9]* from the GTE")
    # Bilinear texture filtering: textured 3D polygons get the filtered flag.
    add_labeled_test(filter-dungeon "game;data" kichijoji --headless "--script=${dungeon}" --frames=120
        --render.internal_scale=4 --render.texture_filtering=bilinear)
    set_tests_properties(filter-dungeon PROPERTIES PASS_REGULAR_EXPRESSION "[1-9][0-9]* polygons filtered")
    set_tests_properties(subpixel-dungeon filter-dungeon PROPERTIES TIMEOUT 600 ENVIRONMENT "${game_env}")
endif()
# The battle script at each value, and an auto battle without presses.
if(EXISTS "${SMT_PHASES}/battle/script.txt")
    add_game_test(battle-speed battle_speed 1200 "data;slow" "-DSCRIPT=${SMT_PHASES}/battle/script.txt"
        "-DAUTO_SCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/battle_auto.txt")
endif()
# An event with several messages at each value, pressed and held.
if(EXISTS "${SMT_PHASES}/event/script.txt")
    add_game_test(text-speed text_speed 1200 "data;slow" "-DPHASE_SCRIPT=${SMT_PHASES}/event/script.txt"
        "-DSCRIPT=${CMAKE_SOURCE_DIR}/driver/scripts/event_text.txt")
endif()
# Random play from each seed: the soak driver picks items from the live game state, so the paths differ per seed and
# reach systems the fixed scripts do not. These seeds completed a 100000 frame run without a crash.
add_game_test(soak soak 1800 "data;slow" -DSEEDS=400,403,406,408 -DFRAMES=20000)
