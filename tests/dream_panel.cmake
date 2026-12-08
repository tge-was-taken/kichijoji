# cmake -DSMT1= -DSCRIPT= -DOUT= -P dream_panel.cmake: runs the dream hall script headless and
# requires it to finish (the info panel's layout read past its table there has no measured PS1 value).
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${SMT1}" --headless "--script=${SCRIPT}" WORKING_DIRECTORY "${OUT}" RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "kichijoji: ${failed}")
endif()
file(STRINGS "${OUT}/result.txt" lines)
string(JOIN "\n" text ${lines})
if(NOT text MATCHES "\n[0-9]+ event 1 1 early [^\n]*scene=4" OR NOT text MATCHES "\n[0-9]+ wait 120 ok" OR NOT text MATCHES "\ndone$")
    message(FATAL_ERROR "the dream hall run did not finish:\n${text}")
endif()
