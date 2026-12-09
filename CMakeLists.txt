cmake_minimum_required(VERSION 4.0)
project(smt-port VERSION 0.1.0 LANGUAGES C CXX)
if(WIN32)
    enable_language(RC)
endif()
set(CMAKE_C_STANDARD 11)
set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_CXX26_STANDARD_COMPILE_OPTION "-std=c++2c")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
if(NOT CMAKE_CXX_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_CXX_COMPILER_VERSION VERSION_GREATER_EQUAL 23
    OR NOT CMAKE_C_COMPILER_ID STREQUAL "Clang" OR NOT CMAKE_C_COMPILER_VERSION VERSION_GREATER_EQUAL 23)
    message(FATAL_ERROR "clang-23 is required")
endif()
set(SMT_SDL3 "${CMAKE_SOURCE_DIR}/tools/sdl3" CACHE PATH "SDL3 install prefix (tools/setup.cs builds it)")
set(SMT_TOOLS "${CMAKE_SOURCE_DIR}/tools/bin" CACHE PATH "Tools published by tools/setup.cs")
if(NOT EXISTS "${SMT_TOOLS}/build" OR NOT EXISTS "${SMT_TOOLS}/ptr32cc")
    message(FATAL_ERROR "Run dotnet tools/setup.cs first")
endif()
set(SMT_SANITIZER "address,undefined,bounds" CACHE STRING "Sanitizers")
# Game memory accesses go through a check that logs each one the port cannot reproduce (docs/bugs.md) and goes on.
option(SMT_CHECK_ACCESS "Log game accesses outside game data and frames" OFF)
set(asm2c_check)
if(SMT_CHECK_ACCESS)
    if(WIN32)
        message(FATAL_ERROR "SMT_CHECK_ACCESS is Linux only")
    endif()
    add_compile_definitions(SMT_CHECK_ACCESS)
    set(asm2c_check check)
endif()
include(cmake/ptr32tools.cmake)
add_compile_options(-Wall -Wextra -Werror -fno-pie -ffp-contract=off -fno-math-errno)
# Game data and functions sit below 4 GiB, so 32-bit game pointers hold host addresses.
if(WIN32)
    add_link_options(-fuse-ld=lld -static -Wl,--image-base=0x50000000 -Wl,--disable-dynamicbase
        -Wl,--disable-high-entropy-va -Wl,--no-undefined)
else()
    # Full RELRO: the GOT is read-only, so a game write past the end of game memory faults there instead of breaking
    # the crash handler's libc calls.
    add_link_options(-fuse-ld=lld-23 -no-pie -Wl,--image-base=0x50000000 -Wl,--no-undefined -Wl,-z,relro,-z,now)
endif()
if(SMT_SANITIZER)
    add_compile_options(-fsanitize=${SMT_SANITIZER} -fno-sanitize-recover=all -fno-omit-frame-pointer
        -ftrivial-auto-var-init=pattern -fstack-protector-strong -O1)
    add_compile_definitions(_GLIBCXX_ASSERTIONS)
    add_link_options(-fsanitize=${SMT_SANITIZER})
    # UBSan's function check puts 8 bytes before a body but not before the ptr32 pass's lowered bodies, which breaks
    # the 16-byte host steps of FunctionIndex.
    if(SMT_SANITIZER MATCHES "undefined")
        add_compile_options(-fno-sanitize=function)
    endif()
else()
    add_compile_options(-O2)
    add_compile_definitions(_FORTIFY_SOURCE=3)
endif()
# Debug info in every build: crash reports show function names and lines (design: errors.md). Windows gets a PDB
# (shipped beside the exe), Linux release a separate kichijoji.debug.
if(WIN32)
    add_compile_options(-g -gcodeview)
elseif(NOT CMAKE_BUILD_TYPE STREQUAL "Debug")
    add_compile_options(-g)
endif()
find_program(tidy NAMES clang-tidy-23)
if(tidy)
    set(CMAKE_CXX_CLANG_TIDY "${tidy};--checks=-*,bugprone-sizeof-expression")
endif()
set(doctest_dir "${CMAKE_SOURCE_DIR}/build/deps/doctest-2.4.12")
if(NOT EXISTS "${doctest_dir}/doctest.h")
    file(DOWNLOAD https://raw.githubusercontent.com/doctest/doctest/v2.4.12/doctest/doctest.h "${doctest_dir}/doctest.h"
        EXPECTED_HASH SHA256=94029a7d32da24a56249658147dbd2b33ff0b9ed665295cbbaf19aafff5b0ced)
endif()
set(toml_dir "${CMAKE_SOURCE_DIR}/build/deps/tomlplusplus-3.4.0")
if(NOT EXISTS "${toml_dir}/toml.hpp")
    file(DOWNLOAD https://raw.githubusercontent.com/marzer/tomlplusplus/v3.4.0/toml.hpp "${toml_dir}/toml.hpp"
        EXPECTED_HASH SHA256=6b5172ad4dd6519aec67b919181fa7a38a2234131e5b2afa232dfe444819783e)
endif()
find_package(SDL3 3.4 REQUIRED CONFIG COMPONENTS SDL3-static PATHS "${SMT_SDL3}" NO_DEFAULT_PATH)
# RmlUi with its FreeType font engine, static, built by tools/setup.cs.
if(WIN32)
    set(ui_suffix "-mingw")
endif()
set(rmlui_prefix "${CMAKE_SOURCE_DIR}/tools/rmlui${ui_suffix}")
set(freetype_prefix "${CMAKE_SOURCE_DIR}/tools/freetype${ui_suffix}")
add_library(freetype STATIC IMPORTED)
set_target_properties(freetype PROPERTIES IMPORTED_LOCATION "${freetype_prefix}/lib/libfreetype.a")
add_library(rmlui STATIC IMPORTED)
set_target_properties(rmlui PROPERTIES IMPORTED_LOCATION "${rmlui_prefix}/lib/librmlui.a"
    INTERFACE_LINK_LIBRARIES freetype INTERFACE_COMPILE_DEFINITIONS RMLUI_STATIC_LIB)
target_include_directories(rmlui SYSTEM INTERFACE "${rmlui_prefix}/include")
# Game C (translations, generated data, tests of both) is marked: every pointer is __ptr32 __uptr.
# Function bodies 16-aligned: FunctionIndex maps host addresses in steps of 16.
# Freestanding: game names such as main get no hosted meaning.
# Freestanding drops the unwind tables on MinGW; Windows needs them to pass an exception through game frames.
set(game_options -ffreestanding -funwind-tables -falign-functions=16 -fwrapv -fno-strict-aliasing -fno-builtin -nostdinc
    -Wno-unused-parameter)
function(add_game_objects target)
    add_library(${target} OBJECT ${ARGN})
    set_target_properties(${target} PROPERTIES C_COMPILER_LAUNCHER "${mark_launcher}")
    target_compile_options(${target} PRIVATE ${game_options})
    # Game data keeps its MIPS alignment; the ptr32 pass caps the access alignment after this check would run.
    if(SMT_SANITIZER MATCHES "undefined")
        target_compile_options(${target} PRIVATE -fno-sanitize=alignment)
    endif()
    # ASan's fake stack would move frames whose address escapes above 4 GiB.
    if(SMT_SANITIZER MATCHES "address")
        target_compile_options(${target} PRIVATE -fsanitize-address-use-after-return=never)
    endif()
    target_include_directories(${target} PRIVATE "${CMAKE_SOURCE_DIR}/include" "${data_dir}" "${asm2c_dir}" "${bug_dir}")
endfunction()

# Game data: one marked block per IDB segment, written at configure from the IDB export and the
# disc files, linked -r with the function stubs so game names stay local.
set(SMT_EXPORT "$ENV{HOME}/.local/state/smt-decomp-work/data/port/export" CACHE PATH "IDB export (tools/ida/export.py)")
set(SMT_DISC "${CMAKE_SOURCE_DIR}/build/disc" CACHE PATH "Disc files (build disc)")
# The English patch disc: its code and data go into the same executable, which runs them when
# started with that disc. Empty: no English.
set(work_disc_en "$ENV{HOME}/.local/state/smt-decomp-work/data/ps1en/disc")
if(EXISTS "${work_disc_en}/enpatch.bin")
    set(SMT_DISC_EN "${work_disc_en}" CACHE PATH "English patch disc files (build disc, with enpatch.bin); empty: none")
else()
    set(SMT_DISC_EN "" CACHE PATH "English patch disc files (build disc, with enpatch.bin); empty: none")
endif()
# The retail Japanese disc image (raw bin) and the English patch (xdelta), for the setup tests; missing: no tests.
set(work_image "$ENV{HOME}/.local/state/smt-decomp-work/data/ps1/image")
set(SMT_DISC_IMAGE "${work_image}/smt1-jp.bin" CACHE FILEPATH "Japanese disc image (raw bin)")
set(SMT_ENGLISH_PATCH "${work_image}/smt1-en-v1.1.xdelta" CACHE FILEPATH "English patch (xdelta)")
set(data_english "")
set(asm2c_english "")
if(SMT_DISC_EN)
    set(data_english "${SMT_DISC_EN}" "${CMAKE_SOURCE_DIR}/src/enpatch.tsv")
    set(asm2c_english "--english=${SMT_DISC_EN},${CMAKE_SOURCE_DIR}/src/enpatch.tsv")
    file(GLOB english_inputs "${SMT_DISC_EN}/*.bin" "${SMT_DISC_EN}/SLPS_031.70")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/enpatch.tsv" ${english_inputs})
endif()
set(data_dir "${CMAKE_BINARY_DIR}/data")
# The original-bug registry (docs/bugs.md): BUG_<id> per src/bugs.tsv row at configure; the bugEntries table, which marks
# the ids with a FIX_BUG use, at build time from the registry and the sources.
include(cmake/bugs.cmake)
set(bug_dir "${CMAKE_BINARY_DIR}/bugs")
write_bug_ids("${CMAKE_SOURCE_DIR}" "${bug_dir}/bug_ids.h")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/src/bugs.tsv")
file(GLOB bug_sources CONFIGURE_DEPENDS src/*.c src/*.cpp include/*.h)
add_custom_command(OUTPUT "${bug_dir}/bug_entries.cpp"
    COMMAND "${CMAKE_COMMAND}" -DMODE=entries "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}" "-DOUTPUT=${bug_dir}/bug_entries.cpp"
        -P "${CMAKE_SOURCE_DIR}/cmake/bugs.cmake"
    DEPENDS "${CMAKE_SOURCE_DIR}/src/bugs.tsv" "${CMAKE_SOURCE_DIR}/cmake/bugs.cmake" ${bug_sources} VERBATIM)
set(asm2c_dir "${CMAKE_BINARY_DIR}/asm2c")
execute_process(COMMAND "${SMT_TOOLS}/data" write "${SMT_EXPORT}" "${SMT_DISC}" "${data_dir}" ${data_english} RESULT_VARIABLE failed)
if(NOT failed)
    execute_process(COMMAND "${SMT_TOOLS}/data" layout "${SMT_EXPORT}" "${data_dir}" RESULT_VARIABLE failed)
endif()
if(failed)
    message(FATAL_ERROR "data write or layout failed")
endif()
include("${data_dir}/sources.cmake")
file(GLOB data_inputs "${SMT_EXPORT}/*.tsv" "${SMT_DISC}/*.bin" "${SMT_DISC}/SLPS_031.70")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SMT_TOOLS}/data" ${data_inputs})
add_game_objects(game-data ${data_sources})
# Game code: asm2c translates every IDB function not in src/replace.tsv into marked C at configure.
execute_process(COMMAND "${SMT_TOOLS}/asm2c" translate "${SMT_EXPORT}" "${SMT_DISC}" "${CMAKE_SOURCE_DIR}/src/replace.tsv"
    "${CMAKE_SOURCE_DIR}/src/redirect.tsv" "${CMAKE_SOURCE_DIR}/src/leftovers.tsv" "${data_dir}/functions.txt"
    "${asm2c_dir}" ${asm2c_check} ${asm2c_english} "--threading=${CMAKE_SOURCE_DIR}/src/threading.tsv"
    RESULT_VARIABLE failed OUTPUT_VARIABLE asm2c_output)
if(failed)
    message(FATAL_ERROR "asm2c translate failed: ${asm2c_output}")
endif()
message(STATUS "${asm2c_output}")
include("${asm2c_dir}/sources.cmake")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${SMT_TOOLS}/asm2c" "${CMAKE_SOURCE_DIR}/src/replace.tsv"
    "${CMAKE_SOURCE_DIR}/src/redirect.tsv" "${CMAKE_SOURCE_DIR}/src/leftovers.tsv" "${CMAKE_SOURCE_DIR}/src/threading.tsv")
add_game_objects(game-code ${asm2c_sources})
# Hand-written marked C bodies of replace.tsv's patch rows; inside game.o they use game names.
add_game_objects(game-patch src/patch.c src/options.c)
if(SMT_DISC_EN)
    target_compile_definitions(game-patch PRIVATE SMT_ENGLISH)
endif()
target_include_directories(game-patch PRIVATE driver)
# The driver (driver/), the same C Redux's driver builds, marked and inside game.o so that it reaches game
# names; src/driver_file.c gives it the port's files.
# Its tables of warps, places, bosses, event locations and talks come from the catalog at build time.
set(SMT_CATALOG "$ENV{HOME}/.local/state/smt-decomp-work/data/catalog" CACHE PATH "Game catalog TSVs (driver tables)")
set(catalog_tables "${CMAKE_BINARY_DIR}/driver/catalog_tables.h")
set(event_callers "${CMAKE_SOURCE_DIR}/driver/scripts/sweeps/event_callers.tsv")
add_custom_command(OUTPUT "${catalog_tables}"
    COMMAND "${SMT_TOOLS}/sweep" header "${SMT_CATALOG}" "${event_callers}" "${catalog_tables}"
    DEPENDS "${SMT_TOOLS}/sweep" "${event_callers}" "${SMT_CATALOG}/maps.tsv" "${SMT_CATALOG}/places.tsv"
        "${SMT_CATALOG}/map_events.tsv" "${SMT_CATALOG}/bosses.tsv" "${SMT_CATALOG}/event_procs.tsv"
        "${SMT_CATALOG}/event_disasm.tsv" "${SMT_CATALOG}/demons.tsv" "${SMT_CATALOG}/encounter_tables.tsv"
        "${SMT_CATALOG}/encounter_areas.tsv" "${SMT_CATALOG}/items.tsv"
        "${SMT_CATALOG}/shops.tsv" "${SMT_CATALOG}/event_battles.tsv" "${SMT_CATALOG}/fusion.tsv" "${SMT_CATALOG}/skills.tsv"
    VERBATIM)
add_game_objects(game-driver driver/driver.c driver/driver_io.c src/driver_file.c "${catalog_tables}")
target_include_directories(game-driver PRIVATE driver "${CMAKE_BINARY_DIR}/driver")
# Bodies of untranslated functions take a host string, so they are plain C.
add_library(game-missing OBJECT "${asm2c_dir}/missing.c")
target_compile_options(game-missing PRIVATE -falign-functions=16 -ffreestanding -funwind-tables -fno-builtin -w)
target_include_directories(game-missing PRIVATE include)
# Native bodies not written yet, outside game.o: they abort, and in the replay run the translated original.
add_library(game-natives OBJECT "${asm2c_dir}/native_stubs.c")
target_compile_options(game-natives PRIVATE -falign-functions=16 -ffreestanding -funwind-tables -fno-builtin -w)
target_include_directories(game-natives PRIVATE include)
# Translations of replaced functions: the replay runs them in place of the native bodies.
add_game_objects(game-replay-code ${asm2c_replay_sources})
# The IDB's struct layouts, asserted by the compiler in a marked unit (32-bit pointers).
add_game_objects(game-layout "${data_dir}/layout.c")
# The stubs take a host string, so they are plain C.
add_library(game-stubs OBJECT "${data_dir}/stubs.c")
target_compile_options(game-stubs PRIVATE -ffreestanding -funwind-tables -fno-builtin -w)
target_include_directories(game-stubs PRIVATE include)
# game.o: the game objects linked -r with game names local, but for the replaced functions (native bodies outside it).
# replay-game.o has the translations of replaced functions in their place, for the replay.
set(game_objects game-data game-stubs game-code game-patch game-driver game-missing)
function(link_game output)
    set(objects)
    foreach(target ${ARGN})
        list(APPEND objects "$<TARGET_OBJECTS:${target}>")
    endforeach()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/${output}.objects" CONTENT "$<JOIN:${objects},\n>\n")
    add_custom_command(OUTPUT "${CMAKE_BINARY_DIR}/${output}"
        COMMAND "${SMT_TOOLS}/build" link-game "${CMAKE_BINARY_DIR}/${output}.objects" "${asm2c_dir}/exports.txt"
            "${CMAKE_BINARY_DIR}/${output}"
        DEPENDS ${ARGN} ${objects} "${CMAKE_BINARY_DIR}/${output}.objects" "${asm2c_dir}/exports.txt" "${SMT_TOOLS}/build"
        VERBATIM)
    set_source_files_properties("${CMAKE_BINARY_DIR}/${output}" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)
endfunction()
if(WIN32)
    # lld has no -r for COFF: link_game writes an archive, linked whole.
    link_game(game.a ${game_objects})
    add_library(game STATIC $<TARGET_OBJECTS:game-natives>)
    # Link options, not a library item: CMake moves a library item out of a -Wl,--whole-archive pair.
    target_link_options(game INTERFACE "SHELL:-Wl,--whole-archive ${CMAKE_BINARY_DIR}/game.a -Wl,--no-whole-archive")
    set_property(TARGET game PROPERTY INTERFACE_LINK_DEPENDS "${CMAKE_BINARY_DIR}/game.a")
    add_custom_target(game-archive DEPENDS "${CMAKE_BINARY_DIR}/game.a")
    add_dependencies(game game-archive)
else()
    link_game(game.o ${game_objects})
    link_game(replay-game.o ${game_objects} game-replay-code)
    add_library(game STATIC "${CMAKE_BINARY_DIR}/game.o" $<TARGET_OBJECTS:game-natives>)
    add_library(replay-game STATIC "${CMAKE_BINARY_DIR}/replay-game.o" $<TARGET_OBJECTS:game-natives>)
    set_target_properties(replay-game PROPERTIES LINKER_LANGUAGE C)
    foreach(target game replay-game)
        target_link_options(${target} INTERFACE "-Wl,-T,${CMAKE_SOURCE_DIR}/cmake/guard_page.ld")
        set_property(TARGET ${target} APPEND PROPERTY INTERFACE_LINK_DEPENDS "${CMAKE_SOURCE_DIR}/cmake/guard_page.ld")
    endforeach()
endif()
set_target_properties(game PROPERTIES LINKER_LANGUAGE C)

# smtVersion (include/version.h), written at every build when it changed: the release tag, else BASE-dev+commit. The
# title screen, crash reports and the log show it.
set(version_file "${CMAKE_BINARY_DIR}/version/version.c")
add_custom_target(version BYPRODUCTS "${version_file}"
    COMMAND "${CMAKE_COMMAND}" "-DSOURCE=${CMAKE_SOURCE_DIR}" "-DBASE=${PROJECT_VERSION}" "-DOUT=${version_file}"
        -P "${CMAKE_SOURCE_DIR}/cmake/version.cmake"
    VERBATIM)
# xz-embedded decodes the English patch's LZMA sections.
add_library(xz STATIC third_party/xz-embedded/xz_crc32.c third_party/xz-embedded/xz_crc64.c
    third_party/xz-embedded/xz_dec_lzma2.c third_party/xz-embedded/xz_dec_stream.c)
target_include_directories(xz SYSTEM PUBLIC third_party/xz-embedded)
target_compile_definitions(xz PUBLIC XZ_DEC_DYNALLOC XZ_USE_CRC64 XZ_DEC_ANY_CHECK)
target_compile_options(xz PRIVATE -w)
# Monocypher checks the Ed25519 signature of release.json.
add_library(monocypher STATIC third_party/monocypher/monocypher.c third_party/monocypher/monocypher-ed25519.c)
target_include_directories(monocypher SYSTEM PUBLIC third_party/monocypher)
target_compile_options(monocypher PRIVATE -w)
# Compressed disc images: libchdr reads .chd (with its LZMA, zstd and FLAC decoders and miniz, which also reads .zip);
# the LZMA SDK reads .7z.
set(chdr_dir third_party/libchdr)
add_library(chdr STATIC ${chdr_dir}/src/libchdr_bitstream.c ${chdr_dir}/src/libchdr_cdrom.c ${chdr_dir}/src/libchdr_chd.c
    ${chdr_dir}/src/libchdr_codec_avhuff.c ${chdr_dir}/src/libchdr_codec_cdfl.c ${chdr_dir}/src/libchdr_codec_cdlz.c
    ${chdr_dir}/src/libchdr_codec_cdzl.c ${chdr_dir}/src/libchdr_codec_cdzs.c ${chdr_dir}/src/libchdr_codec_flac.c
    ${chdr_dir}/src/libchdr_codec_huff.c ${chdr_dir}/src/libchdr_codec_lzma.c ${chdr_dir}/src/libchdr_codec_zlib.c
    ${chdr_dir}/src/libchdr_codec_zstd.c ${chdr_dir}/src/libchdr_flac.c ${chdr_dir}/src/libchdr_huffman.c
    ${chdr_dir}/deps/lzma-26.02/src/LzmaDec.c ${chdr_dir}/deps/miniz-3.1.2/miniz.c ${chdr_dir}/deps/zstd-1.6.0/zstddeclib.c)
target_include_directories(chdr SYSTEM PUBLIC ${chdr_dir}/include ${chdr_dir}/deps/miniz-3.1.2)
target_compile_definitions(chdr PUBLIC MINIZ_NO_STDIO MINIZ_NO_TIME MINIZ_NO_DEFLATE_APIS MINIZ_NO_ARCHIVE_WRITING_APIS
    PRIVATE WANT_RAW_DATA_SECTOR=1 WANT_SUBCODE=1 VERIFY_BLOCK_CRC=1 LOWRAM_TARGET=0
    ZSTDLIB_VISIBLE=ZSTDLIB_HIDDEN ZSTDERRORLIB_VISIBLE=ZSTDERRORLIB_HIDDEN)
target_compile_options(chdr PRIVATE -w)
set(lzma_dir third_party/lzma-sdk)
add_library(lzma-sdk STATIC ${lzma_dir}/7zAlloc.c ${lzma_dir}/7zArcIn.c ${lzma_dir}/7zBuf.c ${lzma_dir}/7zBuf2.c
    ${lzma_dir}/7zCrc.c ${lzma_dir}/7zCrcOpt.c ${lzma_dir}/7zDec.c ${lzma_dir}/7zStream.c ${lzma_dir}/Bcj2.c ${lzma_dir}/Bra.c
    ${lzma_dir}/Bra86.c ${lzma_dir}/BraIA64.c ${lzma_dir}/CpuArch.c ${lzma_dir}/Delta.c ${lzma_dir}/Lzma2Dec.c
    ${lzma_dir}/LzmaDec.c ${lzma_dir}/Ppmd7.c ${lzma_dir}/Ppmd7Dec.c)
target_include_directories(lzma-sdk SYSTEM PUBLIC ${lzma_dir})
target_compile_definitions(lzma-sdk PUBLIC Z7_PPMD_SUPPORT Z7_EXTRACT_ONLY)
target_compile_options(lzma-sdk PRIVATE -w -fno-sanitize=alignment)
# Builds of the release workflow update themselves and send crash reports (when the player allows it).
option(SMT_PUBLIC_RELEASE "Self update and crash reports" OFF)
# Hidden --crash=KIND option for the crash tests; off for builds made for players.
option(SMT_CRASH_TEST "Accept --crash=KIND" ON)
# Units without native bodies of replace.tsv rows, so an archive is safe.
add_library(core src/a2c.cpp src/bug.cpp src/config.cpp src/migrate.cpp src/font.cpp src/play.cpp src/rumble.cpp src/crash.cpp src/scrub.cpp src/log.cpp src/console.cpp src/card_store.cpp src/disc_file.cpp src/disc_image.cpp src/display.cpp src/refresh.cpp
    src/driver.cpp src/functions.cpp src/game.cpp src/memory.cpp src/settings.cpp src/setup.cpp src/requirements.cpp src/sha256.cpp src/update.cpp src/http.cpp src/vblank.cpp src/vcdiff.cpp "${bug_dir}/bug_entries.cpp"
    "${version_file}")
add_dependencies(core version)
target_link_libraries(core PRIVATE xz monocypher chdr lzma-sdk)
if(SMT_CHECK_ACCESS)
    target_sources(core PRIVATE src/access_check.cpp)
endif()
if(WIN32)
    target_sources(core PRIVATE src/section_coff.cpp src/thread_windows.cpp src/card_file_windows.cpp src/refresh_windows.cpp)
    set_source_files_properties(src/crash.cpp PROPERTIES COMPILE_OPTIONS -fms-extensions)    # __try
else()
    target_sources(core PRIVATE src/section_elf.cpp src/thread_posix.cpp src/card_file_posix.cpp src/refresh_posix.cpp)
endif()
if(WIN32 OR SMT_PUBLIC_RELEASE)
    set(SMT_DISC_DIR "data")    # beside the exe
else()
    set(SMT_DISC_DIR "${SMT_DISC}")
endif()
# The app's title: window, dialogs, the settings file's header and the desktop entry.
set(SMT_APP_NAME "Kichijoji")
set(SMT_APP_ID "kichijoji")    # the executable, data folders, desktop entry and Wayland app id
target_compile_definitions(core PUBLIC SMT_APP_NAME="${SMT_APP_NAME}" SMT_APP_ID="${SMT_APP_ID}" SMT_PUBLIC_RELEASE=$<BOOL:${SMT_PUBLIC_RELEASE}>)
target_compile_definitions(core PRIVATE SMT_DISC_DIR="${SMT_DISC_DIR}" SMT_BUILD_KIND="${CMAKE_BUILD_TYPE} ${SMT_SANITIZER}")
if(SMT_CRASH_TEST)
    target_compile_definitions(core PRIVATE SMT_CRASH_TEST)
endif()
if(SMT_DISC_EN)
    target_compile_definitions(core PRIVATE SMT_ENGLISH)
endif()
target_link_libraries(core PRIVATE SDL3::SDL3-static)
if(WIN32)
    target_link_libraries(core PRIVATE dbghelp winhttp)
else()
    target_link_libraries(core PRIVATE ${CMAKE_DL_LIBS})
endif()
# Crash reports: sentry-native with crashpad, built by tools/setup.cs; crashpad_handler runs beside kichijoji.
target_sources(core PRIVATE src/crash_upload.cpp)
if(SMT_PUBLIC_RELEASE)
    if(WIN32)
        set(sentry_prefix "${CMAKE_SOURCE_DIR}/tools/sentry-mingw")
    else()
        set(sentry_prefix "${CMAKE_SOURCE_DIR}/tools/sentry")
        # crashpad_util names libcurl for its upload code, which only crashpad_handler runs: kichijoji needs no libcurl.
        add_library(CURL::libcurl INTERFACE IMPORTED)
    endif()
    find_package(sentry 0.17.7 EXACT REQUIRED CONFIG PATHS "${sentry_prefix}" NO_DEFAULT_PATH)
    set(SMT_SENTRY_DSN "https://061073511c327411ad58ef938199f187@o4511388669902848.ingest.de.sentry.io/4512546150219856"
        CACHE STRING "Sentry DSN of the crash reports")
    set_source_files_properties(src/crash_upload.cpp PROPERTIES COMPILE_DEFINITIONS "SMT_SENTRY_DSN=\"${SMT_SENTRY_DSN}\"")
    target_link_libraries(core PRIVATE sentry::sentry)
    set(SMT_CRASH_HANDLER "${sentry_prefix}/bin/crashpad_handler${CMAKE_EXECUTABLE_SUFFIX}")
endif()
target_include_directories(core PUBLIC include "${asm2c_dir}" "${bug_dir}")
target_include_directories(core SYSTEM PRIVATE "${toml_dir}")
# Shaders: HLSL compiled to SPIR-V (Vulkan) and DXIL (D3D12) by the pinned SDL_shadercross, embedded by render_gpu.cpp.
set(shader_dir "${CMAKE_BINARY_DIR}/shaders")
set(shaders)
set(crt_shaders crt_box_rows.frag crt_box.frag crt_soft.frag crt_kern.frag crt_signal.frag crt_vblur.frag crt_glow_h.frag crt_glow_v.frag
    crt_beam.frag crt_rgb.frag crt_post.frag crt_post_kept.frag)
# draw.frag without the walk or filtering for batches that use neither (render_gpu.cpp drawParts), and draw.vert
# without the walk's outputs for the variants without it.
set(draw_variants draw_walk.frag "-DFILTER=0" draw_filter.frag "-DWALK=0" draw_plain.frag "-DWALK=0,-DFILTER=0"
    draw_plain.vert "-DWALK=0")
# crt_post.frag writing the window's kept copy as a second target.
set(crt_variants crt_post_kept.frag "-DKEPT=1")
foreach(shader draw.vert draw_plain.vert draw.frag draw_walk.frag draw_filter.frag draw_plain.frag display.vert
    display.frag resample.vert resample.frag present.frag ui.vert ui.frag ${crt_shaders})
    set(defines)
    list(FIND draw_variants "${shader}" variant)
    if(NOT variant EQUAL -1)
        string(REGEX REPLACE "^draw_[a-z]+" "draw" source "${shader}")
        set(source "${CMAKE_SOURCE_DIR}/src/shaders/${source}.hlsl")
        math(EXPR variant "${variant} + 1")
        list(GET draw_variants ${variant} defines)
        string(REPLACE "," ";" defines "${defines}")
    elseif(shader MATCHES "^crt_")
        list(FIND crt_variants "${shader}" variant)
        if(variant EQUAL -1)
            set(source "${CMAKE_SOURCE_DIR}/src/shaders/crt/${shader}.hlsl")
        else()
            string(REGEX REPLACE "_kept" "" source "${shader}")
            set(source "${CMAKE_SOURCE_DIR}/src/shaders/crt/${source}.hlsl")
            math(EXPR variant "${variant} + 1")
            list(GET crt_variants ${variant} defines)
        endif()
    else()
        set(source "${CMAKE_SOURCE_DIR}/src/shaders/${shader}.hlsl")
    endif()
    get_filename_component(include "${source}" DIRECTORY)
    if(shader MATCHES "vert$")
        set(stage vertex)
    else()
        set(stage fragment)
    endif()
    foreach(format SPIRV DXIL)
        string(TOLOWER "${format}" extension)
        if(extension STREQUAL "spirv")
            set(extension spv)
        endif()
        set(output "${shader_dir}/${shader}.${extension}")
        add_custom_command(OUTPUT "${output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${shader_dir}"
            COMMAND "${SMT_TOOLS}/shadercross" "${source}" -s HLSL -d ${format} -t ${stage} -e main
                -I "${include}" ${defines} -o "${output}"
            DEPENDS "${source}" "${CMAKE_SOURCE_DIR}/src/shaders/vram.hlsli" "${CMAKE_SOURCE_DIR}/src/shaders/crt/crt.hlsli"
                "${SMT_TOOLS}/shadercross" VERBATIM)
        list(APPEND shaders "${output}")
    endforeach()
endforeach()
add_custom_target(shaders DEPENDS ${shaders})
# #embed stays a directive in the preprocessed text ccache hashes, so an embedded file's content must reach the units
# another way: a force-included header holding the hash of every embedded file.
file(GLOB ui_files CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/res/ui/*" "${CMAKE_SOURCE_DIR}/res/fonts/*")
set(embedded_files ${shaders} ${ui_files} "${CMAKE_SOURCE_DIR}/res/icon/kichijoji.png")
list(JOIN embedded_files "\n" embedded_list)
file(WRITE "${CMAKE_BINARY_DIR}/embedded_files.txt" "${embedded_list}\n")
set(embed_hash "${CMAKE_BINARY_DIR}/embed_hash.h")
add_custom_command(OUTPUT "${embed_hash}"
    COMMAND "${CMAKE_COMMAND}" "-DLIST=${CMAKE_BINARY_DIR}/embedded_files.txt" "-DOUTPUT=${embed_hash}" -P "${CMAKE_SOURCE_DIR}/cmake/embed_hash.cmake"
    DEPENDS ${embedded_files} "${CMAKE_SOURCE_DIR}/cmake/embed_hash.cmake" VERBATIM)
add_custom_target(embed_hash_header DEPENDS "${embed_hash}")
set(icon_dir "${CMAKE_SOURCE_DIR}/res/icon")
# The services with the native bodies of replace.tsv rows (bios, card, cd, gpu, movie, pad, spu) and the host output
# they use: the renderer, sound output and the runtime. An OBJECT library, never an archive:
# its bodies must be plain objects in the link, or the aborting weak ones in the game archive win.
add_library(services OBJECT src/bios.cpp src/card.cpp src/cd.cpp src/gpu.cpp src/movie.cpp src/pad.cpp src/spu.cpp
    src/platform.cpp src/present.cpp src/crt.cpp src/renderer.cpp src/render_gpu.cpp src/redraw.cpp src/near_clip.cpp src/gpudump.cpp src/audio.cpp src/runtime.cpp src/card_dialog.cpp src/snapshot.cpp
    src/save_state.cpp src/autosave.cpp src/options.cpp src/setup_screen.cpp src/ui.cpp src/dialog.cpp src/file_browser.cpp src/crash_screen.cpp)
target_compile_options(services PRIVATE -falign-functions=16)
target_link_libraries(services PUBLIC core SDL3::SDL3-static rmlui)
add_dependencies(services shaders embed_hash_header)
set_source_files_properties(src/platform.cpp PROPERTIES COMPILE_OPTIONS "--embed-dir=${icon_dir};-Wno-c23-extensions;-include;${embed_hash}"
    OBJECT_DEPENDS "${icon_dir}/kichijoji.png")
# #embed searches --embed-dir only; it is a C23 feature clang also takes in C++.
set_source_files_properties(src/render_gpu.cpp src/present.cpp src/crt.cpp PROPERTIES COMPILE_OPTIONS
    "--embed-dir=${shader_dir};-Wno-c23-extensions;-include;${embed_hash}")
set_property(SOURCE src/render_gpu.cpp src/present.cpp src/crt.cpp APPEND PROPERTY OBJECT_DEPENDS ${shaders})
# The UI unit embeds its shaders, documents and font.
set_source_files_properties(src/ui.cpp PROPERTIES COMPILE_OPTIONS
    "--embed-dir=${shader_dir};--embed-dir=${CMAKE_SOURCE_DIR}/res;-Wno-c23-extensions;-include;${embed_hash}" OBJECT_DEPENDS "${shaders};${ui_files}")
# Natives whose names libc also defines: plain C without libc headers.
add_library(libc-natives OBJECT src/libc.c)
target_compile_options(libc-natives PRIVATE -falign-functions=16 -ffreestanding -fno-builtin -nostdinc)
target_include_directories(libc-natives PRIVATE include)
# The GTE and the libgte natives (replace.tsv kind exact), which the replay runs too.
add_library(exact-natives OBJECT src/gte.cpp)
target_compile_options(exact-natives PRIVATE -falign-functions=16)
target_link_libraries(exact-natives PUBLIC core)
# Linking an OBJECT library adds its objects to the target.
add_executable(kichijoji src/main.cpp)
target_link_libraries(kichijoji PRIVATE services exact-natives libc-natives core game SDL3::SDL3-static)
if(SMT_PUBLIC_RELEASE)
    add_custom_command(TARGET kichijoji POST_BUILD COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${SMT_CRASH_HANDLER}"
        $<TARGET_FILE_DIR:kichijoji> VERBATIM)
endif()
if(WIN32)
    file(WRITE "${CMAKE_BINARY_DIR}/kichijoji.rc" "1 ICON \"${icon_dir}/kichijoji.ico\"\n")
    target_sources(kichijoji PRIVATE "${CMAKE_BINARY_DIR}/kichijoji.rc")
    set_source_files_properties("${CMAKE_BINARY_DIR}/kichijoji.rc" PROPERTIES OBJECT_DEPENDS "${icon_dir}/kichijoji.ico")
else()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/kichijoji.desktop" CONTENT "[Desktop Entry]\nType=Application\nName=${SMT_APP_NAME}\nExec=$<TARGET_FILE:kichijoji>\nIcon=${icon_dir}/kichijoji.png\nCategories=Game;\n")
endif()
if(WIN32)
    target_link_options(kichijoji PRIVATE -mwindows -Wl,--pdb=$<TARGET_FILE_DIR:kichijoji>/kichijoji.pdb -Wl,-Map=$<TARGET_FILE_DIR:kichijoji>/kichijoji.map)
else()
    set_target_properties(kichijoji PROPERTIES ENABLE_EXPORTS ON)    # function names in crash reports
    if(NOT SMT_SANITIZER AND CMAKE_BUILD_TYPE STREQUAL "Release")
        # The release runs on systems older than the build's libstdc++.
        target_link_options(kichijoji PRIVATE -static-libstdc++ -static-libgcc)
        add_custom_command(TARGET kichijoji POST_BUILD
            COMMAND objcopy --only-keep-debug $<TARGET_FILE:kichijoji> $<TARGET_FILE_DIR:kichijoji>/kichijoji.debug
            COMMAND objcopy --strip-debug --add-gnu-debuglink=$<TARGET_FILE_DIR:kichijoji>/kichijoji.debug $<TARGET_FILE:kichijoji>
            VERBATIM)
    endif()
endif()

# The replay: each translated function against its Redux vectors. The exact natives' objects
# override the archive's aborting ones.
if(NOT WIN32)
    add_executable(replay src/replay.cpp)
    target_link_libraries(replay PRIVATE exact-natives core replay-game)
    target_compile_definitions(replay PRIVATE SMT_DISC_DIR="${SMT_DISC}")
endif()

enable_testing()
add_subdirectory(tests)
# The release folder: the exe, the README, the license, NOTICE with the third-party license texts, the CRT shader's
# license and credit, and in a public release crashpad_handler. No game data: setup extracts it from the player's disc.
if(WIN32)
    set(readme_os Windows)
    set(readme_needs "Needs Windows 10 or later, a Direct3D 12 GPU")
    set(readme_exe kichijoji.exe)
    set(readme_cmd kichijoji.exe)
    set(readme_data "the data folder")
    set(readme_settings "settings.toml next to the exe")
    set(readme_saves "saves\\")
    set(readme_logs "the logs folder")
    set(readme_symbols " Keep kichijoji.pdb next to kichijoji.exe for crash reports.")
    string(CONCAT readme_updates
        "  On the first start the game asks whether to update itself and whether to send crash reports.\n"
        "  Change both on the ONLINE options page. An update downloads in the background and installs\n"
        "  when you quit; the .update folder holds it and is cleaned on the next start. A crash report\n"
        "  sends the report, the log and a memory dump (crashpad_handler.exe), never your saves.")
    set(package_files kichijoji.exe=$<TARGET_FILE:kichijoji> kichijoji.pdb=$<TARGET_FILE_DIR:kichijoji>/kichijoji.pdb)
    set(dist_os windows)
    set(dist_symbols $<TARGET_FILE:kichijoji> $<TARGET_FILE_DIR:kichijoji>/kichijoji.pdb $<TARGET_FILE_DIR:kichijoji>/kichijoji.map)
else()
    # The Linux release is an AppImage (dist target): a read-only mount, so the user's files are in the XDG folders.
    set(readme_os Linux)
    set(readme_needs "Needs glibc 2.38 or later, a Vulkan GPU")
    set(readme_exe "the AppImage")
    set(readme_cmd "./kichijoji-*.AppImage")
    set(readme_data "~/.local/share/kichijoji/data")
    set(readme_settings "~/.config/kichijoji/settings.toml")
    set(readme_saves "~/.local/share/kichijoji/saves/")
    set(readme_logs "~/.local/state/kichijoji/logs")
    set(readme_symbols "")
    string(CONCAT readme_updates
        "  The AppImage does not update itself: download the new one. On the first start the game asks\n"
        "  whether to send crash reports; change it on the ONLINE options page. A crash report sends the\n"
        "  report, the log and a memory dump (crashpad_handler, which needs libcurl), never your saves.")
    set(package_files kichijoji=$<TARGET_FILE:kichijoji> kichijoji.png=${icon_dir}/kichijoji.png)
    set(dist_os linux)
    set(dist_symbols $<TARGET_FILE:kichijoji> $<TARGET_FILE_DIR:kichijoji>/kichijoji.debug)
endif()
configure_file(docs/readme.txt.in "${CMAKE_BINARY_DIR}/README.txt" @ONLY)
set(SMT_PACKAGE "${CMAKE_BINARY_DIR}/package" CACHE PATH "Output folder of the package target")
add_custom_target(package COMMAND "${SMT_TOOLS}/build" package "${SMT_PACKAGE}" ${package_files}
    "README.txt=${CMAKE_BINARY_DIR}/README.txt" "real-crt-phosphor=${CMAKE_SOURCE_DIR}/src/shaders/crt"
    "LICENSE.txt=${CMAKE_SOURCE_DIR}/LICENSE" "NOTICE.txt=${CMAKE_SOURCE_DIR}/NOTICE" "LICENSES=${CMAKE_SOURCE_DIR}/LICENSES"
    $<$<BOOL:${SMT_PUBLIC_RELEASE}>:$<PATH:GET_FILENAME,${SMT_CRASH_HANDLER}>=${SMT_CRASH_HANDLER}>
    DEPENDS kichijoji VERBATIM COMMAND_EXPAND_LISTS)
# The release archives of the package and the symbols for crash reports, in dist/.
add_custom_target(dist COMMAND "${SMT_TOOLS}/build" dist "${version_file}" "${SMT_PACKAGE}" ${dist_os} "${CMAKE_BINARY_DIR}/dist"
    ${dist_symbols} DEPENDS package version VERBATIM COMMAND_EXPAND_LISTS)
