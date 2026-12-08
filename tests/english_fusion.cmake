# cmake -DSMT1= -DDISC= -DOUT= -P english_fusion.cmake: with the English patch, loading the fusion overlay (2) runs
# the patch's enOnOverlayLoaded, which copies its result text table into the overlay's uniResultTexts.
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}/saves")
file(WRITE "${OUT}/script.txt" "pace on\nmovie skip\nframes 120\nlocation 1 8 61 5 0\nevent 5 1\nexit\n")
execute_process(COMMAND "${SMT1}" --headless "--disc=${DISC}" "--script=${OUT}/script.txt"
    "--card=${OUT}/saves/memory-card.mcd" WORKING_DIRECTORY "${OUT}" RESULT_VARIABLE failed OUTPUT_VARIABLE log
    ERROR_VARIABLE log)
if(failed)
    message(FATAL_ERROR "kichijoji ${failed}\n${log}")
endif()
file(READ "${OUT}/result.txt" result)
if(NOT result MATCHES "- ovl 2 slot=" OR NOT result MATCHES "event 5 1 ok")
    message(FATAL_ERROR "no fusion overlay load in event 5 1:\n${result}")
endif()
