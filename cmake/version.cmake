# cmake -DSOURCE= -DBASE= -DOUT= -P version.cmake: writes OUT (C) with smtVersion, the version of this build, when it
# changed. A release tag vX.Y.Z on HEAD gives X.Y.Z; otherwise git describe of the last tag, or BASE-dev+HASH without
# one; -dirty marks uncommitted changes.
set(version "${BASE}-dev")
execute_process(COMMAND git -C "${SOURCE}" describe --tags --match "v[0-9]*" --dirty
    OUTPUT_VARIABLE described OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
if(NOT failed)
    string(REGEX REPLACE "^v" "" version "${described}")
else()
    execute_process(COMMAND git -C "${SOURCE}" describe --always --dirty
        OUTPUT_VARIABLE hash OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET RESULT_VARIABLE failed)
    if(NOT failed)
        set(version "${BASE}-dev+${hash}")
    endif()
endif()
set(text "const char smtVersion[] = \"${version}\";\n")
if(EXISTS "${OUT}")
    file(READ "${OUT}" old)
endif()
if(NOT old STREQUAL text)
    file(WRITE "${OUT}" "${text}")
endif()
