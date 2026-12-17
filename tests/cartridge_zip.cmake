file(MAKE_DIRECTORY "${FIXTURE_DIR}")
file(MAKE_DIRECTORY "${FIXTURE_DIR}/00-directory.bin")
string(REPEAT "junk" 256 junk)
file(WRITE "${FIXTURE_DIR}/01-not-a-game.bin" "${junk}")
file(WRITE "${FIXTURE_DIR}/02-odd-size.bin" "123")
file(WRITE "${FIXTURE_DIR}/disc.cue" "FILE track.bin BINARY\nTRACK 01 MODE1/2352\nINDEX 01 00:00:00\n")
file(WRITE "${FIXTURE_DIR}/disc.chd" "MComprHD")
file(COPY_FILE "${SECOND_ROM}" "${FIXTURE_DIR}/track.CHD")
file(COPY_FILE "${FIRST_ROM}" "${FIXTURE_DIR}/z-first.rom")
file(COPY_FILE "${SECOND_ROM}" "${FIXTURE_DIR}/a-second.BIN")

execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf ordered.ZIP --format=zip
    00-directory.bin 01-not-a-game.bin 02-odd-size.bin disc.cue disc.chd track.CHD z-first.rom a-second.BIN
    WORKING_DIRECTORY "${FIXTURE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${CMAKE_COMMAND}" -E tar cf cd-only.zip --format=zip disc.cue disc.chd track.CHD
    WORKING_DIRECTORY "${FIXTURE_DIR}" COMMAND_ERROR_IS_FATAL ANY)
file(WRITE "${FIXTURE_DIR}/damaged.zip" "not a ZIP archive")

execute_process(COMMAND "${HEADLESS}" "${FIRST_ROM}" 30001 --frame-hash
    OUTPUT_VARIABLE expected COMMAND_ERROR_IS_FATAL ANY)
execute_process(COMMAND "${HEADLESS}" "${FIXTURE_DIR}/ordered.ZIP" 30001 --frame-hash
    OUTPUT_VARIABLE actual ERROR_VARIABLE error RESULT_VARIABLE result)
if(NOT result EQUAL 0 OR NOT actual STREQUAL expected)
    message(FATAL_ERROR "ZIP should boot the first matching cartridge in archive order: ${actual}${error}")
endif()

foreach(file IN ITEMS cd-only.zip damaged.zip)
    execute_process(COMMAND "${HEADLESS}" "${FIXTURE_DIR}/${file}" 30001
        RESULT_VARIABLE result ERROR_VARIABLE error)
    if(NOT result EQUAL 1 OR NOT error MATCHES "ZIP")
        message(FATAL_ERROR "Expected clear ZIP rejection for ${file}: ${result} ${error}")
    endif()
endforeach()
