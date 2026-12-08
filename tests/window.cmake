# cmake -DSMT1= -DOUT= -P window.cmake: the window close and Alt+Enter through the driver's close and altenter items
# on the title menu.
#   alt-enter: one Alt+Enter writes screen_mode borderless to the settings file.
#   quit: close asks, NO goes back to the game (`- quit prompt`); a second Alt+Enter writes windowed; close again and
#         YES ends the run before the next item.
#   title-menu: CONFIG on the title opens the option pages, the Circle that chose it leaves PRESET as it was, so
#         RIGHT steps it once (closing writes the settings file); QUIT GAME the quit prompt.
#   system-menu: QUIT GAME on the field's system menu opens the quit prompt, NO goes back to the field.
set(title "pace on\nframes 900\ntitle\nhold start 2\nwait 60\nhold circle 2\nwait 30\n")

function(run name script)
    set(dir "${OUT}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    file(WRITE "${dir}/script.txt" "${script}")
    execute_process(COMMAND "${SMT1}" --headless "--settings=${dir}/s.toml" "--script=${dir}/script.txt"
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed ERROR_VARIABLE log)
    if(failed)
        message(FATAL_ERROR "kichijoji ${name}: ${failed}\n${log}")
    endif()
    file(READ "${dir}/result.txt" result)
    set(result "${result}" PARENT_SCOPE)
    set(log "${log}" PARENT_SCOPE)
    set(mode "")
    if(EXISTS "${dir}/s.toml")
        file(STRINGS "${dir}/s.toml" mode REGEX "^screen_mode = ")
    endif()
    set(mode "${mode}" PARENT_SCOPE)
endfunction()

run(alt-enter "${title}altenter\nwait 2\nexit\n")
if(NOT mode STREQUAL "screen_mode = \"borderless\"")
    message(FATAL_ERROR "alt-enter: ${mode}")
endif()

run(quit "${title}altenter\nclose\nwait 20\nhold left 2\nwait 10\nhold right 2\nwait 10\nhold circle 2\nwait 20\naltenter\nclose\nwait 10\nhold left 2\nwait 10\nhold circle 2\nwait 20\ntag after\nexit\n")
if(NOT result MATCHES "\n- quit prompt frames=4[0-9]\n")
    message(FATAL_ERROR "quit: no NO answer\n${result}")
endif()
if(result MATCHES "tag after" OR NOT log MATCHES "smtAnswerQuit: quit")
    message(FATAL_ERROR "quit: YES did not end the run\n${result}")
endif()
if(NOT mode STREQUAL "screen_mode = \"windowed\"")
    message(FATAL_ERROR "quit: ${mode}")
endif()

run(title-menu "${title}wait 60\nhold down 2\nwait 8\nhold down 2\nwait 8\nhold down 2\nwait 8\nhold circle 2\nwait 60\nhold right 2\nwait 8\nhold square 2\nwait 40\nhold down 2\nwait 8\nhold circle 2\nwait 30\nhold circle 2\nwait 30\ntag after\nexit\n")
if(NOT log MATCHES "options: wrote")
    message(FATAL_ERROR "title-menu: CONFIG did not open, or opening it stepped PRESET\n${log}")
endif()
if(NOT result MATCHES "\n- quit prompt frames=[0-9]+\n" OR NOT result MATCHES "tag after")
    message(FATAL_ERROR "title-menu: QUIT GAME\n${result}")
endif()

run(system-menu "pace on\nframes 900\nfield 0 0 22 83 0\nwait 30\nhold start 2\nwait 30\nhold down 2\nwait 8\nhold down 2\nwait 8\nhold down 2\nwait 8\nhold triangle 2\nwait 8\nhold circle 2\nwait 20\nhold circle 2\nwait 20\ntag after\nexit\n")
if(NOT result MATCHES "\n- quit prompt frames=[0-9]+\n" OR NOT result MATCHES "tag after"
        OR NOT log MATCHES "smtAnswerQuit: go on")
    message(FATAL_ERROR "system-menu: QUIT GAME\n${result}")
endif()
