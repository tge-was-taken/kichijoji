# cmake -DSMT1= -DVIDEO= -DOUT= -P null_access.cmake: a player run (a window, no driver script) with --crash=nullread
# goes on after its null page writes and reads, reads 0, and logs and reports each of the two code sites once. A fault
# would leave the crash screen waiting for a press, hence the time limit below the test's.
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "SDL_VIDEO_DRIVER=${VIDEO}" SDL_AUDIO_DRIVER=dummy "${SMT1}" --hidden-windows --frames=30
    "--settings=${OUT}/s.toml" "--card=${OUT}/card.mcd" --audio.master_volume=0 --crash=nullread "--log-dir=${OUT}"
    --hang-seconds=${HANG_SECONDS} WORKING_DIRECTORY "${OUT}" TIMEOUT 100 RESULT_VARIABLE code ERROR_VARIABLE log)
if(NOT code EQUAL 0)
    message(FATAL_ERROR "exit code ${code}, expected 0\n${log}")
endif()
foreach(line "null read gave 0:3" "null pointer write at 00000010 [^\n]*went on without it:1"
        "null pointer read at 00000010 [^\n]*went on with 0:1" "frames 30:1")
    string(REGEX MATCH "^(.*):([0-9]+)$" parts "${line}")
    set(pattern "${CMAKE_MATCH_1}")
    set(expected "${CMAKE_MATCH_2}")
    string(REGEX MATCHALL "${pattern}" found "${log}")
    list(LENGTH found count)
    if(NOT count EQUAL expected)
        message(FATAL_ERROR "${count} lines \"${pattern}\", expected ${expected}\n${log}")
    endif()
endforeach()
file(GLOB reports "${OUT}/null-access-*.txt")
list(LENGTH reports count)
if(NOT count EQUAL 2)
    message(FATAL_ERROR "${count} null access reports, expected 2\n${log}")
endif()
file(GLOB crashes "${OUT}/crash-*.txt")
if(crashes)
    message(FATAL_ERROR "crash report ${crashes}\n${log}")
endif()
