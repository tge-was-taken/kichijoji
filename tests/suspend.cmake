# cmake -DSMT1= -DOUT= [-DDISC=] -P suspend.cmake: the game's suspend save. The field system menu's QUIT writes the
# suspend file (savStoreLocation kind 2) and returns to the title; a second run's CONTINUE resumes at the same `- state`
# (a save state taken before the QUIT is the reference). Runs on the Japanese disc with the original preset and, with
# DISC, on the English disc with vanilla+.
file(REMOVE_RECURSE "${OUT}")
set(boot "pace on\nmovie skip\nframes 300\n")
set(suspend "${boot}field 1 8 61 5 0\nsave\nfield 1 9 20 10 0\ngive 5 3\nmoney 1234 56\nsavestate\nwait 10\n\
keys start none*4 circle none*4 circle none*4\npress circle 8\nwaitovl 7 3000\npress none 0\nexit\n")
set(resume "${boot}title\nload continue\nexit\n")

# Runs SCRIPT in OUT/NAME with ARGN as extra options; sets NAME_lines (driver lines).
function(run name script)
    set(dir "${OUT}/${name}")
    file(MAKE_DIRECTORY "${dir}/saves")
    file(WRITE "${dir}/script.txt" "${script}")
    execute_process(COMMAND "${SMT1}" --headless "--script=${dir}/script.txt" "--card=${OUT}/${CARD}" ${ARGN}
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed OUTPUT_VARIABLE log ERROR_VARIABLE log)
    if(failed)
        message(FATAL_ERROR "${name}: kichijoji ${failed}\n${log}")
    endif()
    file(STRINGS "${dir}/result.txt" lines)
    set(${name}_lines "${lines}" PARENT_SCOPE)
endfunction()

# Suspends with ARGN's options, then CONTINUE from the title of a new run must give the state saved before the QUIT.
function(check name)
    set(CARD "${name}.mcd")
    run(${name}-suspend "${suspend}" --play.save_states=true ${ARGN})
    set(lines "${${name}-suspend_lines}")
    if(NOT lines MATCHES "- savestate taken[^;]*;(- state scene=[^;]*)")
        message(FATAL_ERROR "${name}: no reference state:\n${lines}")
    endif()
    set(saved "${CMAKE_MATCH_1}")
    if(NOT lines MATCHES "waitovl 7 3000 ok")
        message(FATAL_ERROR "${name}: QUIT did not return to the title:\n${lines}")
    endif()
    run(${name}-continue "${resume}" ${ARGN})
    set(lines "${${name}-continue_lines}")
    if(NOT lines MATCHES "load start[^;]*;(- [^;]*;)*(- state scene=[^;]*)" OR NOT CMAKE_MATCH_2 STREQUAL saved)
        message(FATAL_ERROR "${name}: CONTINUE gave '${CMAKE_MATCH_2}', suspended '${saved}':\n${lines}")
    endif()
    message(STATUS "${name}: ${saved}")
endfunction()

check(jp-original --preset=original)
if(DISC)
    check(en-vanilla-plus "--disc=${DISC}" --preset=vanilla+)
endif()
