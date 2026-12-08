# cmake -DSMT1= -DFRAMEDIFF= -DFRAME= -DREFERENCE= -DRECT= -DMAX= [-DSKIP=] -DOUT= -P frame.cmake: runs kichijoji headless to
# FRAME, dumps its VRAM and fails when more than MAX pixels outside the SKIP rectangles differ from REFERENCE
# (tools/framediff.cs).
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${SMT1}" --headless --frames=${FRAME} --dump-frame=${FRAME} WORKING_DIRECTORY "${OUT}"
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "kichijoji: ${failed}")
endif()
execute_process(COMMAND "${FRAMEDIFF}" "${REFERENCE}" "${OUT}/vram-${FRAME}.bin" "${RECT}" "${OUT}" "${MAX}" "${SKIP}"
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "framediff: ${failed}")
endif()
