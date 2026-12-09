# cmake -DSMT1= -DVIDEO= -DOUT= -P crash_screen.cmake: a fault in a player run (a window, no driver script) starts the
# crash screen, a process of its own; --dialog-answer=0 presses Restart, which starts the game again with
# --load-autosave, and that run loads the autosave a driver run wrote before.
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}/saves")
file(WRITE "${OUT}/script.txt" "pace on\nmovie skip\nframes 300\nfield 1 8 61 5 0\nsave 1\nfield 1 9 20 10 0\nwait 60\nexit\n")
execute_process(COMMAND "${SMT1}" --headless "--script=${OUT}/script.txt" "--card=${OUT}/saves/memory-card.mcd"
    --play.autosave=true WORKING_DIRECTORY "${OUT}" RESULT_VARIABLE code OUTPUT_VARIABLE log ERROR_VARIABLE log)
if(code OR NOT EXISTS "${OUT}/saves/autosave.auto")
    message(FATAL_ERROR "no autosave written (exit ${code})\n${log}")
endif()
# The crash screen and the restarted game write to the same pipes, so the output holds all three processes. A second
# fault would leave a crash screen without --dialog-answer waiting, so the run has a time limit below the test's.
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "SDL_VIDEO_DRIVER=${VIDEO}" SDL_AUDIO_DRIVER=dummy "${SMT1}"
    --hidden-windows --frames=300 "--settings=${OUT}/s.toml" "--card=${OUT}/saves/memory-card.mcd" --audio.master_volume=0
    --crash=abort --dialog-answer=0 "--log-dir=${OUT}" --hang-seconds=${HANG_SECONDS} WORKING_DIRECTORY "${OUT}"
    TIMEOUT 150 RESULT_VARIABLE code OUTPUT_VARIABLE log ERROR_VARIABLE log)
if(NOT code EQUAL 3)
    message(FATAL_ERROR "exit code ${code}, expected 3\n${log}")
endif()
# The restart waits for the crashed run to end; a run started before finds its memory card and saves locked.
if(log MATCHES "is in use by another process")
    message(FATAL_ERROR "the restarted run found the crashed run's files locked\n${log}")
endif()
foreach(line "making fault abort" "DialogScreen: Kichijoji" "runDialog: Kichijoji answered 0"
        "runCrashScreen: restarted with --load-autosave" "smtEndAutosaveBoot: loaded the autosave" "frames 300")
    string(FIND "${log}" "${line}" at)
    if(at LESS 0)
        message(FATAL_ERROR "no \"${line}\"\n${log}")
    endif()
endforeach()
file(GLOB reports "${OUT}/crash-*.txt")
list(LENGTH reports count)
if(NOT count EQUAL 1)
    message(FATAL_ERROR "${count} crash reports, expected 1\n${log}")
endif()
