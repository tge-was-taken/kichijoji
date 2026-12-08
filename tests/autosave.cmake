# cmake -DSMT1= -DOUT= -P autosave.cmake: play.autosave. A room change writes saves/autosave.auto and the title's LOAD GAME
# list loads it (AUTO, row 4) at the written state, as --load-autosave does at boot; the indicator shows during the write and 1 s after; a change during
# an event or a battle is written once the field is idle again; nothing is written where the game forbids its suspend
# (a "suspend save not allowed" tile, or START opening no system menu); a damaged file is refused and the list still
# loads file 1; the original preset writes nothing.
file(REMOVE_RECURSE "${OUT}")
set(boot "pace on\nmovie skip\nframes 300\n")
set(room "${boot}field 1 8 61 5 0\nsave 1\nfield 1 9 20 10 0\nwait 60\nexit\n")

# Runs SCRIPT in OUT/NAME with ARGN as extra options; sets NAME_lines (driver lines) and NAME_log.
function(run name script)
    set(dir "${OUT}/${name}")
    file(MAKE_DIRECTORY "${dir}/saves")
    file(WRITE "${dir}/script.txt" "${script}")
    execute_process(COMMAND "${SMT1}" --headless "--script=${dir}/script.txt" "--card=${dir}/saves/memory-card.mcd" ${ARGN}
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(failed)
        message(FATAL_ERROR "${name}: kichijoji ${failed}\n${log}")
    endif()
    file(STRINGS "${dir}/result.txt" lines)
    set(${name}_lines "${lines}" PARENT_SCOPE)
    set(${name}_log "${log}" PARENT_SCOPE)
endfunction()

# Copies run FROM's saves to run TO's.
function(copy_saves from to)
    file(MAKE_DIRECTORY "${OUT}/${to}/saves")
    foreach(file memory-card.mcd autosave.auto)
        file(COPY_FILE "${OUT}/${from}/saves/${file}" "${OUT}/${to}/saves/${file}")
    endforeach()
endfunction()

# Sets VAR to the frame of NAME's first `- autosave written` line and VAR_state to the `- state` line after it; fails
# when there is none or the write was not on the idle field.
function(get_write name var)
    if(NOT "${${name}_lines}" MATCHES "- autosave written frame=([0-9]+);(- state scene=[^;]*)")
        message(FATAL_ERROR "${name}: no autosave written:\n${${name}_lines}")
    endif()
    set(${var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
    set(${var}_state "${CMAKE_MATCH_2}" PARENT_SCOPE)
    if(NOT CMAKE_MATCH_2 MATCHES " boot=3 mode=255 ")
        message(FATAL_ERROR "${name}: written outside the idle field: ${CMAKE_MATCH_2}")
    endif()
endfunction()

# Sets VAR to the frame of NAME's ITEM ok line.
function(get_ok_frame name item var)
    if(NOT "${${name}_lines}" MATCHES "[0-9]+ ${item} ok [^;]* frame=([0-9]+) ")
        message(FATAL_ERROR "${name}: ${item} did not end ok:\n${${name}_lines}")
    endif()
    set(${var} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

# The room change writes the file once.
run(room "${room}" --play.autosave=true)
get_write(room room_frame)
string(REGEX MATCHALL "- autosave written" writes "${room_lines}")
list(LENGTH writes count)
file(SIZE "${OUT}/room/saves/autosave.auto" size)
if(NOT count EQUAL 1 OR NOT size EQUAL 6820 OR NOT room_frame_state MATCHES "scene=1 map=9 x=20 y=10 ")
    message(FATAL_ERROR "room: ${count} writes, ${size} bytes, ${room_frame_state}:\n${room_lines}")
endif()
message(STATUS "room: ${room_frame_state}")

# The indicator shows from the write for at least 1 s (30 game frames).
if(NOT "${room_lines}" MATCHES "- autosave indicator frames=([0-9]+)" OR CMAKE_MATCH_1 LESS 30)
    message(FATAL_ERROR "room: the indicator showed ${CMAKE_MATCH_1} frames:\n${room_lines}")
endif()
message(STATUS "indicator: ${CMAKE_MATCH_1} frames")

# Map 9 (10,10) is a "suspend save not allowed" tile; with event bit 229 START opens no system menu. Neither writes.
run(tile "${boot}field 1 8 61 5 0\nsave 1\nfield 1 9 10 10 0\nwait 60\nexit\n" --play.autosave=true)
run(nomenu "${boot}field 1 8 61 5 0\nbit 229\nfield 1 9 20 10 0\nwait 60\nexit\n" --play.autosave=true)
foreach(name tile nomenu)
    if(EXISTS "${OUT}/${name}/saves/autosave.auto" OR "${${name}_lines}" MATCHES "- autosave (written|indicator)")
        message(FATAL_ERROR "${name}: an autosave was written where the game forbids a suspend:\n${${name}_lines}")
    endif()
endforeach()
message(STATUS "tile, nomenu: nothing written")

# AUTO loads the written location, party and flags.
copy_saves(room load)
run(load "${boot}title\nload 4\nexit\n")
if(NOT "${load_lines}" MATCHES "load 4 start[^;]*;(- [^;]*;)*(- state scene=[^;]*)" OR
   NOT CMAKE_MATCH_2 STREQUAL room_frame_state)
    message(FATAL_ERROR "load: loaded '${CMAKE_MATCH_2}', written '${room_frame_state}':\n${load_lines}")
endif()
message(STATUS "load: ${CMAKE_MATCH_2}")

# --load-autosave (the crash screen's Restart) boots into the written state, the title and movies passed by itself;
# without an autosave the title stays.
copy_saves(room boot)
run(boot "pace on\nframes 3000\ningame\nexit\n" --load-autosave)
if(NOT "${boot_lines}" MATCHES "ingame start[^;]*;(- [^;]*;)*(- state scene=[^;]*)" OR
   NOT CMAKE_MATCH_2 STREQUAL room_frame_state)
    message(FATAL_ERROR "boot: loaded '${CMAKE_MATCH_2}', written '${room_frame_state}':\n${boot_lines}")
endif()
message(STATUS "boot: ${CMAKE_MATCH_2}")
run(boot_none "pace on\nmovie skip\nframes 300\ntitle\nexit\n" --load-autosave)
if(NOT "${boot_none_lines}" MATCHES "title (ok|budget)")
    message(FATAL_ERROR "boot_none: the title did not stay:\n${boot_none_lines}")
endif()

# The event changes the map at its start; the write waits for its end.
run(event "${boot}field 1 8 61 5 0\nwait 30\nevent 20 84\nwait 30\nexit\n" --play.autosave=true)
get_write(event event_frame)
get_ok_frame(event "event 20 84" event_end)
# The driver logs the end a frame after the game's.
math(EXPR event_early "${event_frame} + 2")
if(event_early LESS event_end)
    message(FATAL_ERROR "event: written at frame ${event_frame}, the event ended at ${event_end}:\n${event_lines}")
endif()
message(STATUS "event: written at frame ${event_frame}, the event ended at ${event_end}")

# The walk to the encounter steps through a door; the write waits for the battle's end.
run(battle "${boot}field 1 8 61 5 2\nwait 30\nbattle 0 1 2\nwait 60\nexit\n" --play.autosave=true)
get_write(battle battle_frame)
get_ok_frame(battle "battle 0 1 2" battle_end)
if(battle_frame LESS battle_end)
    message(FATAL_ERROR "battle: written at frame ${battle_frame}, the battle ended at ${battle_end}:\n${battle_lines}")
endif()
message(STATUS "battle: written at frame ${battle_frame}, the battle ended at ${battle_end}")

# A damaged file: AUTO does not load, the list stays and file 1 loads (one step back from the save, facing away).
copy_saves(room damaged)
file(APPEND "${OUT}/damaged/saves/autosave.auto" "x")
run(damaged "${boot}title\nload 4\nload 1\nexit\n")
string(FIND "${damaged_log}" "the autosave is not loaded" at)
if(at LESS 0 OR NOT "${damaged_lines}" MATCHES "load 4 stuck" OR
   NOT "${damaged_lines}" MATCHES "load 1 start[^;]*;(- [^;]*;)*- state scene=1 map=8 x=61 y=6 ")
    message(FATAL_ERROR "damaged: not refused, or file 1 did not load:\n${damaged_lines}\n${damaged_log}")
endif()
message(STATUS "damaged: refused, file 1 loads")

# The original preset never writes.
run(original "${room}" --preset=original)
if(EXISTS "${OUT}/original/saves/autosave.auto" OR "${original_lines}" MATCHES "- autosave written")
    message(FATAL_ERROR "original: an autosave was written:\n${original_lines}")
endif()
message(STATUS "original: nothing written")
