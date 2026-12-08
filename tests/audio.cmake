# cmake -DSMT1= -DAUDIODIFF= -DFRAMES= -DREFERENCE= -DREF_FROM= -DPORT_FROM= -DSECONDS= -DMAX= -DOUT= -P audio.cmake:
# runs kichijoji headless for FRAMES, dumps its audio and fails when the error against REFERENCE exceeds MAX percent
# (tools/audiodiff.cs, onsets searched from REF_FROM and PORT_FROM seconds).
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${SMT1}" --headless --frames=${FRAMES} "--dump-audio=${OUT}/port.wav" WORKING_DIRECTORY "${OUT}"
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "kichijoji: ${failed}")
endif()
execute_process(COMMAND "${AUDIODIFF}" compare "${REFERENCE}" "${OUT}/port.wav" ${REF_FROM} ${PORT_FROM} ${SECONDS} ${MAX}
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "audiodiff: ${failed}")
endif()
