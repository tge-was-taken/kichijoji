# cmake -DSMT1= -DPNGCOUNT= -DSCRIPT= -DOUT= -P wide_haze.cmake: the dream hall's haze (the frame before drawn half
# blended over the 3D) at 16:9 and 4:3 headless. The haze keeps its 4:3 place, so the wide middle's 3D rows equal the
# 4:3 picture but for a few pixels (8000 differ by more than 16 with the haze stretched to the wide width), and the
# wide sides show no frame art gray.
set(frames 390-400)
foreach(ratio "16:9" "off")
    string(REPLACE ":" "x" name "${ratio}")
    set(dir "${OUT}/${name}")
    file(REMOVE_RECURSE "${dir}")
    file(MAKE_DIRECTORY "${dir}")
    execute_process(COMMAND "${SMT1}" --headless "--script=${SCRIPT}" "--render.widescreen=${ratio}" --dump-screen
        "--dump-frame=${frames}" WORKING_DIRECTORY "${dir}" RESULT_VARIABLE failed OUTPUT_QUIET ERROR_QUIET)
    if(failed)
        message(FATAL_ERROR "kichijoji ${SCRIPT} ${ratio}: ${failed}")
    endif()
endforeach()
foreach(frame RANGE 390 400)
    set(image "${OUT}/16x9/screen-${frame}.png")
    execute_process(COMMAND "${PNGCOUNT}" --tolerance=16 "${OUT}/off/screen-${frame}.png" "70,16,288,120" 100 "${image}"
        RESULT_VARIABLE failed OUTPUT_VARIABLE counts)
    if(failed)
        message(FATAL_ERROR "frame ${frame}: the wide middle differs from 4:3\n${counts}")
    endif()
    execute_process(COMMAND "${PNGCOUNT}" 313129 "16,16,54,208/-70,16,54,208" 300 "${image}"
        RESULT_VARIABLE failed OUTPUT_VARIABLE counts)
    if(failed)
        message(FATAL_ERROR "frame ${frame}: frame art gray beside the view\n${counts}")
    endif()
endforeach()
