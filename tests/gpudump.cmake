# cmake -DSMT1= -DFRAMEDIFF= -DDUMP= -DFRAMES= -DREFERENCES= -DMAX= -DOUT= [-DARGS=] -P gpudump.cmake: plays the GPU dump
# DUMP, writes VRAM after each vsync in FRAMES and fails when more than MAX pixels differ from the matching REFERENCES
# file. ARGS: more kichijoji arguments, separated by ';'.
file(MAKE_DIRECTORY "${OUT}")
string(REPLACE "," ";" frames "${FRAMES}")
string(REPLACE "," ";" references "${REFERENCES}")
execute_process(COMMAND "${SMT1}" "--play-dump=${DUMP}" "--dump-frame=${FRAMES}" ${ARGS} WORKING_DIRECTORY "${OUT}"
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "kichijoji: ${failed}")
endif()
foreach(frame reference IN ZIP_LISTS frames references)
    execute_process(COMMAND "${FRAMEDIFF}" "${reference}" "${OUT}/vram-${frame}.bin" 0,0,1024,512 "${OUT}" "${MAX}"
        RESULT_VARIABLE failed)
    if(failed)
        message(FATAL_ERROR "framediff vsync ${frame}: ${failed}")
    endif()
endforeach()
