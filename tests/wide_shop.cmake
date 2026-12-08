# cmake -DSMT1= -DSCRIPT= -DOUT= -P wide_shop.cmake: the antique shop at 16:9 headless. Its picture covers the 3D, so
# the wide sides and the columns the 4:3 frame art held are black, not the corridor's 3D, and the HUD panels that sit
# off screen in 4:3 stay off the black sides. The dump is the frame with the buy list open.
set(frame 300)
set(expected "f519e7ef76ea9c3171343c053e0b8b40bcf79c97fa51c4e5e557f11006eb7aa3")
file(REMOVE_RECURSE "${OUT}")
file(MAKE_DIRECTORY "${OUT}")
execute_process(COMMAND "${SMT1}" --headless "--script=${SCRIPT}" --render.widescreen=16:9 --dump-screen
    "--dump-frame=${frame}" WORKING_DIRECTORY "${OUT}" RESULT_VARIABLE failed OUTPUT_QUIET ERROR_QUIET)
if(failed)
    message(FATAL_ERROR "kichijoji ${SCRIPT}: ${failed}")
endif()
file(SHA256 "${OUT}/screen-${frame}.png" hash)
if(NOT hash STREQUAL expected)
    message(FATAL_ERROR "the antique shop at 16:9, frame ${frame}: ${hash}, not ${expected} (${OUT}/screen-${frame}.png)")
endif()
