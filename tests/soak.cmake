# cmake -DSMT1= -DOUT= -DSEEDS=A,B,... -DFRAMES= -P soak.cmake: a headless `soak SEED FRAMES` run per seed (random play
# from the seed, see driver/README.md) must end without a crash, abort or bad read. A failure names the seed and frame.
file(REMOVE_RECURSE "${OUT}")
string(REPLACE "," ";" seeds "${SEEDS}")
foreach(seed ${seeds})
    set(dir "${OUT}/${seed}")
    file(MAKE_DIRECTORY "${dir}")
    file(WRITE "${dir}/script.txt" "pace on\nmovie skip\nframes 300\nsoak ${seed} ${FRAMES}\nexit\n")
    execute_process(COMMAND "${SMT1}" --headless "--script=${dir}/script.txt" "--card=${dir}/memory-card.mcd"
        "--log-dir=${dir}" "--settings=${dir}/settings.toml" --play.save_states=true
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed OUTPUT_VARIABLE log ERROR_VARIABLE log)
    file(STRINGS "${dir}/result.txt" frames REGEX " frame=[0-9]+")
    list(POP_BACK frames last)
    string(REGEX MATCH "frame=[0-9]+" frame "${last}")
    file(GLOB reports "${dir}/crash-*.txt")
    if(failed OR reports OR NOT EXISTS "${dir}/result.txt")
        string(REGEX MATCH "[^\n]*(a2cBadRead|a2cBreak|ERROR: AddressSanitizer|runtime error)[^\n]*" cause "${log}")
        message(FATAL_ERROR "soak ${seed}: kichijoji ${failed} at ${frame}: ${cause}\n${reports}\n"
            "replay: driver soak OUT 1 ${FRAMES} ${seed}")
    endif()
    message(STATUS "soak ${seed}: ${frame}")
endforeach()
