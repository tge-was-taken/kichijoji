# cmake -DSMT1= -DPNGCOUNT= -DSCRIPT= -DOUT= -P interpolation_coverage.cmake: walks the dungeon headless with frame
# interpolation at 16:9 and 21:9 (normal and Square turns, steps) and checks that the images between frames cover the
# wide edges beside the 4:3 view: at most a few pixels of the frame art's colour show through there.
set(frameColour 293131)
# Single pixel cracks between polygons, as the game's own frames have: most in an image and in all of them.
foreach(aspect "16:9;428;40;1100" "21:9;560;110;4000")
    list(POP_FRONT aspect ratio width maxPixels maxTotal)
    string(REPLACE ":" "x" name "${ratio}")
    set(dir "${OUT}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    execute_process(COMMAND "${SMT1}" --headless "--script=${SCRIPT}" --render.frame_interpolation=true
        "--render.widescreen=${ratio}" --display.fps_cap=240 --dump-frame=240-299 --dump-screen --frames=310
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed OUTPUT_QUIET ERROR_QUIET)
    if(failed)
        message(FATAL_ERROR "kichijoji ${ratio}: ${failed}")
    endif()
    file(GLOB images "${dir}/screen-*-*.png")
    list(LENGTH images count)
    if(count LESS 300)
        message(FATAL_ERROR "${ratio}: ${count} images between frames")
    endif()
    # The 3D rows beside the 4:3 view, inside the frame art's border.
    math(EXPR side "(${width} - 320) / 2")
    math(EXPR edge "${side} - 15")
    execute_process(COMMAND "${PNGCOUNT}" ${frameColour} "15,15,${edge},209/-${side},15,${edge},209" ${maxPixels}
        ${images} RESULT_VARIABLE failed OUTPUT_VARIABLE counts)
    if(failed)
        message(FATAL_ERROR "${ratio}: images between frames miss more than ${maxPixels} pixels beside the view\n${counts}")
    endif()
    string(REGEX MATCH "total [0-9]+" total "${counts}")
    string(REPLACE "total " "" totalPixels "${total}")
    if(totalPixels GREATER maxTotal)
        message(FATAL_ERROR "${ratio}: images between frames miss ${totalPixels} pixels beside the view, more than ${maxTotal}")
    endif()
    message(STATUS "${ratio}: ${count} images between frames, ${total} pixels uncovered")
endforeach()
