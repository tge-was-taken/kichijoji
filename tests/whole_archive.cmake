# cmake -DAR= -DARCHIVE= -DMAP= -P whole_archive.cmake: every member of the game archive is in the link map, i.e. loaded.
# A member that only holds functions called through the table is loaded on demand otherwise, and the weak aborting
# bodies of the stubs run in its place.
execute_process(COMMAND "${AR}" t "${ARCHIVE}" OUTPUT_VARIABLE members RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "${AR} t ${ARCHIVE}: ${failed}")
endif()
file(READ "${MAP}" map)
string(REPLACE "\n" ";" members "${members}")
set(missing "")
foreach(member ${members})
    if(member AND NOT map MATCHES "[ \t/]${member}:\\(")
        list(APPEND missing ${member})
    endif()
endforeach()
if(missing)
    message(FATAL_ERROR "archive members not linked: ${missing}")
endif()
