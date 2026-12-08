# cmake -DSMT1= -DFRAMEDIFF= -DSCRIPT= -DRESULT= -DFRAMES= -DREFERENCES= -DRECT= -DMAX= [-DSKIP=] [-DDISC=] -DOUT= -P phase.cmake:
# runs a driver script headless, fails unless its result.txt matches the regex RESULT, and compares VRAM at each of
# FRAMES (comma separated) with the Redux dump at the same place in REFERENCES; more than MAX differing pixels outside
# the SKIP rectangles fail (tools/framediff.cs).
file(MAKE_DIRECTORY "${OUT}")
string(REPLACE "," ";" frames "${FRAMES}")
string(REPLACE "," ";" references "${REFERENCES}")
set(disc "")
if(DISC)
    set(disc "--disc=${DISC}")
endif()
file(REMOVE "${OUT}/result.txt")
execute_process(COMMAND "${SMT1}" --headless ${disc} "--script=${SCRIPT}" "--dump-frame=${FRAMES}" WORKING_DIRECTORY "${OUT}"
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "kichijoji: ${failed}")
endif()
file(READ "${OUT}/result.txt" output)
if(NOT output MATCHES "${RESULT}")
    message(FATAL_ERROR "no line matches ${RESULT}:\n${output}")
endif()
foreach(frame reference IN ZIP_LISTS frames references)
    execute_process(COMMAND "${FRAMEDIFF}" "${reference}" "${OUT}/vram-${frame}.bin" "${RECT}" "${OUT}/${frame}" "${MAX}" "${SKIP}"
        RESULT_VARIABLE failed)
    if(failed)
        message(FATAL_ERROR "framediff of frame ${frame}: ${failed}")
    endif()
endforeach()
