# cmake -DSMT1= -DOUT= -P options.cmake: the options screen's port pages against the command line. Each run opens the
# screen on 2D map 0, presses the buttons, closes it, and walks two squares south; the walk line shows the movement speed.
#   apply: R1 (GAMEPLAY), three DOWN past PRESET, RIGHT sets movement speed fast, SQUARE closes: the walk and the settings file equal
#          --play.movement_speed=fast without the screen.
#   defaults: the same, then DEFAULTS and YES: the walk equals the standard speed and the file holds standard.
#   close: the file is written on close and not before.
#   rows: AUDIO, with fewer rows than the screen shows, draws the empty row boxes as GAMEPLAY draws its last row's box.
set(prefix "pace on\nmovie skip\nframes 60\nmap2d 0\nframes 200\n")
set(suffix "wait 30\npress cross 4\nwait 30\nwalk down 2\nexit\n")

# Writes script text, runs it with ARGS and sets WALK_VAR to its walk line without the frame and vsync.
function(run name script args walk_var)
    set(dir "${OUT}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    file(WRITE "${dir}/script.txt" "${script}")
    execute_process(COMMAND "${SMT1}" --headless "--settings=${dir}/s.toml" "--script=${dir}/script.txt" ${args}
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed)
    if(failed)
        message(FATAL_ERROR "kichijoji ${name}: ${failed}")
    endif()
    file(STRINGS "${dir}/result.txt" lines REGEX "^[0-9]+ walk ")
    list(LENGTH lines count)
    if(NOT count EQUAL 1)
        message(FATAL_ERROR "${name}: ${count} walk lines")
    endif()
    string(REGEX REPLACE "^[0-9]+ | frame=.*$" "" walk "${lines}")
    set(${walk_var} "${walk}" PARENT_SCOPE)
endfunction()

# A run whose settings end as they began writes no file: that is the standard speed.
function(get_speed name out_var)
    if(NOT EXISTS "${OUT}/${name}/s.toml")
        set(${out_var} "movement_speed = \"standard\"" PARENT_SCOPE)
        return()
    endif()
    file(STRINGS "${OUT}/${name}/s.toml" line REGEX "^movement_speed = ")
    set(${out_var} "${line}" PARENT_SCOPE)
endfunction()

set(walk_only "${prefix}walk down 2\nexit\n")
run(standard "${walk_only}" "" standard_walk)
run(fast-argument "${walk_only}" "--play.movement_speed=fast" fast_walk)
if(standard_walk STREQUAL fast_walk)
    message(FATAL_ERROR "fast and standard walk the same: ${standard_walk}")
endif()

set(change "options r1 down down down right")
run(apply "${prefix}${change} square\n${suffix}" "" apply_walk)
if(NOT apply_walk STREQUAL fast_walk)
    message(FATAL_ERROR "menu: ${apply_walk}\nargument: ${fast_walk}")
endif()
get_speed(apply apply_speed)
if(NOT apply_speed STREQUAL "movement_speed = \"fast\"")
    message(FATAL_ERROR "apply: settings file has '${apply_speed}'")
endif()

# Up from row 3 reaches row 0 (PRESET), EXIT, ALL DEFAULTS, then PAGE DEFAULTS; the answer starts at NO.
run(defaults "${prefix}${change} up up up up up up circle right circle square\n${suffix}" "" defaults_walk)
if(NOT defaults_walk STREQUAL standard_walk)
    message(FATAL_ERROR "defaults: ${defaults_walk}\nstandard: ${standard_walk}")
endif()
get_speed(defaults defaults_speed)
if(NOT defaults_speed STREQUAL "movement_speed = \"standard\"")
    message(FATAL_ERROR "defaults: settings file has '${defaults_speed}'")
endif()

# The settings file is written on close: after the walk it is there, in a run that never opens the screen it is not.
if(EXISTS "${OUT}/standard/s.toml")
    message(FATAL_ERROR "standard: a settings file without the screen")
endif()
# NO leaves the value: the answer is left at NO.
run(defaults-no "${prefix}${change} up up up up up up circle circle square\n${suffix}" "" no_walk)
if(NOT no_walk STREQUAL fast_walk)
    message(FATAL_ERROR "defaults NO: ${no_walk}\nfast: ${fast_walk}")
endif()
message(STATUS "standard: ${standard_walk}\nfast: ${fast_walk}")

# The left end of the last row's box (x 17-25, y 130-141, left of the label) in both display buffers, as hex.
function(get_row_box name buttons out_var)
    set(dir "${OUT}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    file(WRITE "${dir}/script.txt" "${prefix}options ${buttons}\nexit\n")
    execute_process(COMMAND "${SMT1}" --headless "--script=${dir}/script.txt" WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed)
    file(STRINGS "${dir}/result.txt" done REGEX " options .* ok .*frame=[0-9]+")
    string(REGEX REPLACE ".* frame=([0-9]+).*" "\\1" frame "${done}")
    if(failed OR NOT frame MATCHES "^[0-9]+$")
        message(FATAL_ERROR "${name}: ${failed} ${done}")
    endif()
    execute_process(COMMAND "${SMT1}" --headless "--script=${dir}/script.txt" "--dump-frame=${frame}"
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed)
    if(failed OR NOT EXISTS "${dir}/vram-${frame}.bin")
        message(FATAL_ERROR "${name}: no dump at ${frame}")
    endif()
    set(box "")
    foreach(top 130 370)
        foreach(line RANGE 0 11)
            math(EXPR offset "((${top} + ${line}) * 1024 + 17) * 2")
            file(READ "${dir}/vram-${frame}.bin" pixels OFFSET ${offset} LIMIT 18 HEX)
            string(APPEND box "${pixels}")
        endforeach()
    endforeach()
    set(${out_var} "${box}" PARENT_SCOPE)
endfunction()

get_row_box(rows-gameplay "r1" gameplay_box)
get_row_box(rows-audio "r1 r1 r1 r1 r1" audio_box)
if(NOT gameplay_box STREQUAL audio_box)
    message(FATAL_ERROR "rows: AUDIO's empty last row differs from GAMEPLAY's last row box")
endif()
