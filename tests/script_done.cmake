# cmake -DSMT1= -DSCRIPT= -DOUT= [-DDISC=] [-DARGS=] [-DREJECT=] -P script_done.cmake: runs a driver script headless and
# requires it to reach its end (a game bug fixed in patch.c would crash the run before) with no result line matching
# the regex REJECT.
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
set(disc "")
if(DISC)
    set(disc "--disc=${DISC}")
endif()
separate_arguments(args UNIX_COMMAND "${ARGS}")
execute_process(COMMAND "${SMT1}" --headless ${disc} ${args} "--script=${SCRIPT}" "--card=${OUT}/memory-card.mcd"
    "--settings=${OUT}/settings.toml" --play.save_states=true WORKING_DIRECTORY "${OUT}" RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "kichijoji: ${failed}")
endif()
file(STRINGS "${OUT}/result.txt" lines)
string(JOIN "\n" text ${lines})
if(NOT text MATCHES "\ndone$")
    message(FATAL_ERROR "the script did not finish:\n${text}")
endif()
if(REJECT AND text MATCHES "${REJECT}")
    message(FATAL_ERROR "a result line matches ${REJECT}:\n${text}")
endif()
