# cmake -DSMT1= -DOUT= -P device_lost.cmake: the GPU device is lost (the driver's losedevice) while turning in the
# dungeon and while walking on the 2D map, with frame interpolation, widescreen and the CRT filter on. Headless, the
# frames after each loss equal those of the same run without one: VRAM comes back from the CPU copy. In a window
# (the SDL video driver VIDEO), the window thread makes the device again
# and the game runs to its end.
set(settings --render.frame_interpolation=true --render.widescreen=16:9 --display.screen_filter=crt)

# The script, with `lose` at each loss: "losedevice", or "wait 0" for the run without.
function(write_script path lose)
    file(WRITE "${path}" "pace on\nmovie skip\nframes 60\nfield 1 8 61 5 0\nframes 200\nhold left 20\n${lose}\n"
        "hold left 40\nwait 60\n${lose}\nhold right 30\nframes 60\nmap2d 0\nframes 200\nwait 30\n${lose}\n"
        "walk down 4\nwait 30\nexit\n")
endfunction()

function(run_game dir lose)
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    write_script("${dir}/script.txt" "${lose}")
    execute_process(COMMAND "${CMAKE_COMMAND}" -E env SDL_AUDIO_DRIVER=dummy ${ARGN} "--script=${dir}/script.txt"
        ${settings} --audio.master_volume=0
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed OUTPUT_VARIABLE out ERROR_VARIABLE log)
    file(WRITE "${dir}/log.txt" "${out}${log}")
    if(failed)
        message(FATAL_ERROR "kichijoji in ${dir}: ${failed}\n${log}")
    endif()
    set(log "${out}${log}" PARENT_SCOPE)
endfunction()

function(count_recreates log expected where)
    string(REGEX MATCHALL "gpu: device lost \\([^\n]*\\), made again" made "${log}")
    list(LENGTH made count)
    if(NOT count EQUAL expected)
        message(FATAL_ERROR "${where}: the device was made again ${count} times, not ${expected}\n${log}")
    endif()
endfunction()

# Headless: every 20th frame from 200 on; those the run without losses wrote are compared.
set(frames "")
foreach(frame RANGE 200 1600 20)
    list(APPEND frames ${frame})
endforeach()
string(REPLACE ";" "," dumped "${frames}")
run_game("${OUT}/headless-plain" "wait 0" "${SMT1}" --headless --dump-screen "--dump-frame=${dumped}")
run_game("${OUT}/headless-lost" "losedevice" "${SMT1}" --headless --dump-screen "--dump-frame=${dumped}")
count_recreates("${log}" 3 headless)
set(same 0)
set(previousDiffers FALSE)
set(total 0)
foreach(frame ${frames})
    set(plain "${OUT}/headless-plain/screen-${frame}.png")
    set(lost "${OUT}/headless-lost/screen-${frame}.png")
    if(NOT EXISTS "${plain}")
        continue()
    endif()
    math(EXPR total "${total} + 1")
    set(last ${frame})
    if(NOT EXISTS "${lost}")
        message(FATAL_ERROR "headless: no screen at frame ${frame} after a loss")
    endif()
    file(SHA256 "${plain}" a)
    file(SHA256 "${lost}" b)
    if(a STREQUAL b)
        math(EXPR same "${same} + 1")
        set(previousDiffers FALSE)
    else()
        if(previousDiffers)
            message(FATAL_ERROR "headless: screens differ at two dumps in a row, at frame ${frame}")
        endif()
        list(APPEND differ ${frame})
        set(previousDiffers TRUE)
    endif()
endforeach()
if(total LESS 10)
    message(FATAL_ERROR "headless: ${total} screens written, too few")
endif()
# A frame right after a loss may show pixels the GPU drew and never read back, gone with the device; the next dump
# must be equal again.
message(STATUS "headless: ${same} of ${total} screens equal the run without losses; differ: ${differ}")
list(LENGTH differ differCount)
if(differCount GREATER 3 OR previousDiffers)
    message(FATAL_ERROR "headless: screens differ from the run without losses at frames ${differ}")
endif()

set(video "${VIDEO}")
run_game("${OUT}/window" "losedevice" "SDL_VIDEO_DRIVER=${video}" "${SMT1}" --hidden-windows "--settings=${OUT}/window/s.toml"
    "--dump-frame=${dumped}" --dump-window --hang-seconds=${HANG_SECONDS})
count_recreates("${log}" 3 window)
if(NOT EXISTS "${OUT}/window/window-${last}.png")
    message(FATAL_ERROR "window: no window image at frame ${last}\n${log}")
endif()
