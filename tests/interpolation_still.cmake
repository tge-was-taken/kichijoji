# cmake -DSMT1= -DPNGCOUNT= -DSCRIPT= -DOUT= -P interpolation_still.cmake: stands still in the dungeon headless with frame
# interpolation (vanilla+, 4:3 and 16:9) and checks that the images between frames show the same walls as the frames:
# only the HUD's moving bar differs. Nearest textures are pinned: bilinear samples a small moving HUD element differently
# between frames, which is unrelated to interpolation.
foreach(aspect "off;320" "16:9;428")
    list(POP_FRONT aspect ratio width)
    string(REPLACE ":" "x" name "${ratio}")
    set(dir "${OUT}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    execute_process(COMMAND "${SMT1}" --headless "--script=${SCRIPT}" --preset=vanilla+ --render.frame_interpolation=true
        "--render.widescreen=${ratio}" --render.texture_filtering=nearest --display.fps_cap=240 --dump-frame=300-301
        --dump-screen --frames=302
        WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed OUTPUT_QUIET ERROR_QUIET)
    if(failed)
        message(FATAL_ERROR "kichijoji ${ratio}: ${failed}")
    endif()
    file(GLOB images "${dir}/screen-*-*.png")
    list(LENGTH images count)
    if(count LESS 7)
        message(FATAL_ERROR "${ratio}: ${count} images between frames")
    endif()
    # All but rows 143-144, where the bar below the 3D view moves.
    execute_process(COMMAND "${PNGCOUNT}" "${dir}/screen-300.png" "0,0,${width},143/0,145,${width},95" 0
        "${dir}/screen-301.png" ${images} RESULT_VARIABLE failed OUTPUT_VARIABLE counts)
    if(failed)
        message(FATAL_ERROR "${ratio}: images while standing still differ from frame 300\n${counts}")
    endif()
    message(STATUS "${ratio}: ${count} images between frames equal frame 300")
endforeach()
