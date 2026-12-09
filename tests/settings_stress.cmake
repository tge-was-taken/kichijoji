# cmake -DSMT1= -DOUT= -DVIDEO= -P settings_stress.cmake: turns around in the dungeon in a window while the render and screen
# filter settings change every few frames, so the game thread remakes its textures while the window thread presents.
# The script stays under the driver's 8192 byte limit. The window uses the SDL video driver VIDEO.
set(dir "${OUT}")
file(REMOVE_RECURSE "${dir}")
file(MAKE_DIRECTORY "${dir}")

set(changes
    "render.internal_scale 4" "render.widescreen 16:9" "display.screen_filter crt" "render.frame_interpolation false"
    "render.widescreen off" "render.internal_scale 1" "render.dithering off" "render.widescreen 21:9"
    "render.frame_interpolation true" "render.internal_scale 8" "render.widescreen 16:9" "render.texture_filtering bilinear"
    "render.geometry_precision subpixel" "render.internal_scale 2" "render.widescreen off" "display.screen_filter sharp_bilinear"
    "render.dithering original" "render.widescreen 16:9" "render.internal_scale 1" "display.screen_filter crt")
set(script "pace on\nmovie skip\nframes 60\nfield 1 8 61 5 0\nframes 100000\n")
set(count 0)
foreach(round RANGE 3)
    foreach(change ${changes})
        math(EXPR walk "1 + (${count} % 3)")
        math(EXPR pause "${count} % 3")
        # Turns, which move the view without meeting enemies.
        set(direction left)
        if(round GREATER 1)
            set(direction right)
        endif()
        string(APPEND script "setting ${change}\nhold ${direction} ${walk}\nwait ${pause}\n")
        math(EXPR count "${count} + 1")
    endforeach()
endforeach()
string(APPEND script "exit\n")
file(WRITE "${dir}/script.txt" "${script}")

set(video "${VIDEO}")
# The dummy audio driver: CI machines have no audio device.
execute_process(COMMAND "${CMAKE_COMMAND}" -E env "SDL_VIDEO_DRIVER=${video}" SDL_AUDIO_DRIVER=dummy "${SMT1}" "--settings=${dir}/s.toml"
    "--script=${dir}/script.txt" --hidden-windows --audio.master_volume=0 --hang-seconds=${HANG_SECONDS}
    WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed ERROR_VARIABLE log)
file(WRITE "${dir}/log.txt" "${log}")
if(failed)
    message(FATAL_ERROR "kichijoji: ${failed}\n${log}")
endif()
string(REGEX MATCHALL "smtSetSetting: " set "${log}")
list(LENGTH set applied)
if(NOT applied EQUAL count)
    message(FATAL_ERROR "${applied} of ${count} settings applied\n${log}")
endif()
if(NOT log MATCHES "renderer: internal scale 8, [^\n]*width 560")
    message(FATAL_ERROR "the renderer never ran at scale 8 in widescreen\n${log}")
endif()
