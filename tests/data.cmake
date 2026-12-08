# The startup fill: kichijoji writes its game data after filling it from the disc, and data check compares that with the
# disc files and the IDB's pointer targets.
execute_process(COMMAND "${SMT1}" --headless "--disc=${DISC}" "--dump-data=${OUT}" RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "kichijoji --dump-data: ${failed}")
endif()
execute_process(COMMAND "${DATA}" check "${SMT1}" "${EXPORT}" "${DISC}" "${OUT}" RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "data check: ${failed}")
endif()
