# cmake -DSMT1= -DVIDEO= -DOUT= -P update_restart.cmake: a player run (a window, no driver script) finds a newer
# release in a local folder (--update-source, signed with a key made here), and --dialog-answer=0 presses Restart now.
# The run ends, installs the release over its copy of the executable and starts the installed one, a script that
# writes its arguments. release.json is a FIFO written after DELAY seconds, so the restart comes during the game's
# opening movie, where a run used to wait forever for vblanks that had stopped.
file(REMOVE_RECURSE "${OUT}")
set(app "${OUT}/app")
set(release "${OUT}/release")
set(top "kichijoji-9.9.9-linux-x86_64")
file(MAKE_DIRECTORY "${app}" "${release}/v9.9.9" "${OUT}/stage/${top}")
file(COPY "${SMT1}" DESTINATION "${app}")
get_filename_component(exe "${SMT1}" NAME)
file(WRITE "${OUT}/stage/${top}/${exe}" "#!/bin/sh\necho \"$@\" > \"$(dirname \"$0\")/relaunched.txt\"\n")
file(CHMOD "${OUT}/stage/${top}/${exe}" PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE)
file(WRITE "${OUT}/stage/${top}/release-files.txt" "${exe}\nrelease-files.txt\n")
set(archive "${release}/v9.9.9/${top}.tar.xz")
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cJf "${archive}" "${top}" WORKING_DIRECTORY "${OUT}/stage"
    RESULT_VARIABLE failed)
if(failed)
    message(FATAL_ERROR "tar: ${failed}")
endif()
file(SIZE "${archive}" size)
file(SHA256 "${archive}" sha256)
file(WRITE "${OUT}/release.json" "{\"format\": 1, \"game\": \"smt1\", \"version\": \"9.9.9\", \"notes\": \"# Kichijoji 9.9.9\\n\\n- A fix.\",
  \"files\": [{\"os\": \"linux\", \"arch\": \"x86_64\", \"name\": \"${top}.tar.xz\", \"size\": ${size}, \"sha256\": \"${sha256}\"}]}")

function(run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE failed OUTPUT_VARIABLE out ERROR_VARIABLE out)
    if(failed)
        message(FATAL_ERROR "${ARGN}: ${failed}\n${out}")
    endif()
endfunction()
run(openssl genpkey -algorithm ed25519 -out "${OUT}/key.pem")
run(openssl pkey -in "${OUT}/key.pem" -pubout -outform DER -out "${OUT}/key.der")
run(openssl pkeyutl -sign -rawin -inkey "${OUT}/key.pem" -in "${OUT}/release.json" -out "${OUT}/release.sig")
run(openssl base64 -A -in "${OUT}/release.sig" -out "${release}/release.json.sig")
# The DER public key ends with the 32 raw key bytes.
file(READ "${OUT}/key.der" der HEX)
string(LENGTH "${der}" length)
math(EXPR start "${length} - 64")
string(SUBSTRING "${der}" ${start} 64 key)
run(mkfifo "${release}/release.json")

# The writer gives up after a while, so a run that never reads the FIFO does not leave it waiting.
execute_process(COMMAND sh -c "sleep ${DELAY}; timeout 60 cp \"$0\" \"$1\"" "${OUT}/release.json" "${release}/release.json"
    COMMAND "${CMAKE_COMMAND}" -E env "SDL_VIDEO_DRIVER=${VIDEO}" SDL_AUDIO_DRIVER=dummy "${app}/${exe}"
    --hidden-windows "--settings=${OUT}/s.toml" "--card=${OUT}/memory-card.mcd" --audio.master_volume=0 --dialog-answer=0
    "--log-dir=${OUT}" "--update-source=${release}" "--update-key=${key}" WORKING_DIRECTORY "${OUT}"
    TIMEOUT 120 RESULTS_VARIABLE codes OUTPUT_VARIABLE log ERROR_VARIABLE log)
if(NOT codes STREQUAL "0;0")
    message(FATAL_ERROR "exit codes ${codes}, expected 0;0\n${log}")
endif()
foreach(line "update: 9.9.9 is ready to install" "askRestart: 9.9.9 restart now" "installUpdate: 9.9.9 installed")
    string(FIND "${log}" "${line}" at)
    if(at LESS 0)
        message(FATAL_ERROR "no \"${line}\"\n${log}")
    endif()
endforeach()
# The installed release starts on its own, after this run ended.
foreach(i RANGE 50)
    if(EXISTS "${app}/relaunched.txt")
        break()
    endif()
    execute_process(COMMAND "${CMAKE_COMMAND}" -E sleep 0.1)
endforeach()
if(NOT EXISTS "${app}/relaunched.txt")
    message(FATAL_ERROR "the installed release did not start\n${log}")
endif()
file(READ "${app}/relaunched.txt" args)
string(FIND "${args}" "--update-source=${release}" at)
if(at LESS 0)
    message(FATAL_ERROR "the installed release started with \"${args}\", not the run's arguments")
endif()
