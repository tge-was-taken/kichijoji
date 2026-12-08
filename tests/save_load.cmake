# cmake -DSMT1= -DOUT= [-DDISC=] [-DEXE_OUT=] -P save_load.cmake: a new game saves from the dungeon corridor to a
# card file that does not exist yet (the game formats it first), then a second run loads the save from the title and must arrive at
# the saved place (one step back, facing the other way, as savStoreLocation stores it), then return to the title, whose
# HUD task reads past its layout table into kernel RAM. EXE_OUT: OUT as SMT1 names it
# (a Windows path when a Windows exe runs from WSL).
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
if(NOT EXE_OUT)
    set(EXE_OUT "${OUT}")
endif()
set(card "${EXE_OUT}/saves/memory-card.mcd")
set(disc "")
if(DISC)
    set(disc "--disc=${DISC}")
endif()
file(WRITE "${OUT}/save.txt" "pace on\nframes 300\nfield 1 8 61 5 0\nsave 1\nexit\n")
file(WRITE "${OUT}/load.txt" "pace on\nframes 300\ntitle\nload\nexit\n")

function(run name result)
    file(REMOVE "${OUT}/result.txt")
    execute_process(COMMAND "${SMT1}" --headless ${disc} "--script=${EXE_OUT}/${name}.txt" "--card=${card}"
        WORKING_DIRECTORY "${OUT}" RESULT_VARIABLE failed OUTPUT_VARIABLE log ERROR_VARIABLE log)
    file(WRITE "${OUT}/${name}.log" "${log}")
    if(failed)
        message(FATAL_ERROR "${name}: kichijoji ${failed}\n${log}")
    endif()
    file(RENAME "${OUT}/result.txt" "${OUT}/${name}-result.txt")
    file(READ "${OUT}/${name}-result.txt" output)
    if(NOT output MATCHES "${result}")
        message(FATAL_ERROR "${name}: no line matches ${result}:\n${output}")
    endif()
endfunction()

run(save "save 1 ok .*boot=3 scene=1 map=8 x=61 y=5 ")
if(NOT EXISTS "${OUT}/saves/memory-card.mcd")
    message(FATAL_ERROR "the save wrote no card file ${card}")
endif()
run(load "- scene 1 map=8 x=61 y=6 dir=4 .*load ok .*boot=2 ")
