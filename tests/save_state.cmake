# cmake -DSMT1= -DOUT= -P save_state.cmake: play.save_states. In each scene a run saves a state, plays on and loads
# it: the `- state` lines of the save and the load match. A run from the title loads the dungeon's state; damaged,
# other version, off, movie and card access requests are refused.
file(REMOVE_RECURSE "${OUT}")
set(boot "pace on\nmovie skip\nframes 300\n")
set(title "${boot}title\nwait 200\nloadstate\nwait 10\nexit\n")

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

# The `- state` line after `- savestate taken` and after `- loadstate loaded` in NAME's lines must match.
function(check_scene name)
    string(REGEX MATCH "- savestate taken[^;]*;(- state scene=[^;]*)" taken "${${name}_lines}")
    set(saved "${CMAKE_MATCH_1}")
    string(REGEX MATCH "- loadstate loaded[^;]*;(- state scene=[^;]*)" unused "${${name}_lines}")
    set(loaded "${CMAKE_MATCH_1}")
    if(saved STREQUAL "" OR NOT saved STREQUAL loaded)
        message(FATAL_ERROR "${name}: saved '${saved}', loaded '${loaded}':\n${${name}_lines}")
    endif()
    set(${name}_saved "${saved}" PARENT_SCOPE)
    message(STATUS "${name}: ${saved}")
endfunction()

# NAME's request is refused with TEXT in the log and no state is taken or loaded.
function(check_refused name text)
    if(NOT "${${name}_lines}" MATCHES "- state refused" OR "${${name}_lines}" MATCHES "- (savestate taken|loadstate loaded)")
        message(FATAL_ERROR "${name}: not refused:\n${${name}_lines}")
    endif()
    string(FIND "${${name}_log}" "${text}" at)
    if(at LESS 0)
        message(FATAL_ERROR "${name}: no '${text}' in the log:\n${${name}_log}")
    endif()
    message(STATUS "${name}: refused, ${text}")
endfunction()

set(scenes dungeon map event battle menu shop)
set(dungeon "${boot}field 1 8 61 5 2\ngive 5 3\nbit 100\nsavestate\nwait 10\nwalk down 1\nloadstate\nwait 10\nexit\n")
set(map "pace on\nmovie skip\nframes 60\nmap2d 0\nframes 200\nwalk down 2\nsavestate\nwait 10\nwalk down 2\nloadstate\nwait 10\nexit\n")
# Event text: taken 150 frames into the event.
set(event "${boot}location 1 8 61 5 0\nsavestate 150\nevent 20 84\nloadstate\nwait 10\nexit\n")
set(battle "${boot}frames 400\nlocation 1 8 61 5 2\nsavestate 250\nbattle 0 1 2\nloadstate\nwait 60\nexit\n")
set(menu "${boot}field 1 8 61 5 2\nhold start 1\nwait 40\nsavestate\nwait 10\nhold down 1\nwait 20\nloadstate\nwait 20\nexit\n")
# The antique dealer's shop menu (overlay 4), past its greeting.
set(shop "${boot}field 1 8 61 5 2\npress circle 30\nsavestate 250\nevent 12 1\npress none 0\nloadstate\nwait 30\nexit\n")
foreach(name ${scenes})
    run(${name} "${${name}}" --play.save_states=true)
    check_scene(${name})
endforeach()
if(NOT battle_saved MATCHES " mode=1 ")
    message(FATAL_ERROR "battle: not taken in a battle: ${battle_saved}")
endif()
if(NOT menu_saved MATCHES " mode=4 ")
    message(FATAL_ERROR "menu: not taken in the system menu: ${menu_saved}")
endif()
if(NOT shop_lines MATCHES "- ovl 4 [^;]*;.*- savestate taken")
    message(FATAL_ERROR "shop: the shop overlay was not loaded before the save:\n${shop_lines}")
endif()

# From the title: the dungeon's state.
file(MAKE_DIRECTORY "${OUT}/title/saves" "${OUT}/damaged/saves")
file(COPY_FILE "${OUT}/dungeon/saves/savestate.state" "${OUT}/title/saves/savestate.state")
run(title "${title}" --play.save_states=true)
string(REGEX MATCH "- loadstate loaded[^;]*;(- state scene=[^;]*)" unused "${title_lines}")
if(NOT CMAKE_MATCH_1 STREQUAL dungeon_saved)
    message(FATAL_ERROR "title: loaded '${CMAKE_MATCH_1}', saved '${dungeon_saved}':\n${title_lines}")
endif()
message(STATUS "title: ${CMAKE_MATCH_1}")

file(COPY_FILE "${OUT}/dungeon/saves/savestate.state" "${OUT}/damaged/saves/savestate.state")
file(APPEND "${OUT}/damaged/saves/savestate.state" "x")
run(damaged "${title}" --play.save_states=true)
check_refused(damaged "the save state is not loaded")

string(ASCII 2 1 1 1 version)
file(WRITE "${OUT}/version/saves/savestate.state" "SMT1STAT${version}xxxxxxxxxxxxxxxxxxxxxxxxxxxx")
run(version "${title}" --play.save_states=true)
check_refused(version "another build")

run(off "${boot}field 1 8 61 5 2\nsavestate\nwait 10\nexit\n" --play.save_states=false)
check_refused(off "Save states are off")
if(EXISTS "${OUT}/off/saves/savestate.state")
    message(FATAL_ERROR "off: savestate.state was written")
endif()

run(movie "pace on\nsavestate movie\nmovie skip\nframes 300\ntitle\nexit\n" --play.save_states=true)
check_refused(movie "Not during a movie")

run(card "${boot}field 1 8 61 5 0\nsavestate card\nsave 1\nexit\n" --play.save_states=true)
check_refused(card "Not during card access")
if(NOT card_lines MATCHES "save 1 ok")
    message(FATAL_ERROR "card: the save did not finish:\n${card_lines}")
endif()
