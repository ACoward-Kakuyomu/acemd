cmake_minimum_required(VERSION 3.25)
project(acemd VERSION 1.0.1 LANGUAGES C CXX)

if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

function(acemd_add_chdr)
    set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
    set(BUILD_SHARED_LIBS OFF)
    set(INSTALL_STATIC_LIBS OFF)
    set(WITH_LZMA_ASM OFF)
    set(MINIZ_ARCHIVE_APIS ON)
    set(MINIZ_DEFLATE_APIS OFF)
    set(CHDR_VERIFY_BLOCK_CRC ON)
    add_subdirectory(third_party/libchdr EXCLUDE_FROM_ALL)
    if(NOT TARGET miniz)
        add_subdirectory(third_party/libchdr/deps/miniz-3.1.1 EXCLUDE_FROM_ALL)
    endif()
endfunction()
acemd_add_chdr()

add_library(sqlite STATIC third_party/sqlite/sqlite3.c)
target_include_directories(sqlite SYSTEM PUBLIC third_party/sqlite)
target_compile_definitions(sqlite PRIVATE SQLITE_OMIT_LOAD_EXTENSION)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(ace68k_cpu STATIC third_party/ace68k/src/cpu/m68000.cpp)
target_include_directories(ace68k_cpu PUBLIC third_party/ace68k/src)
add_library(acesms_z80 STATIC third_party/acesms/src/core/cpu/Z80.cpp)
target_include_directories(acesms_z80 PUBLIC third_party/acesms/src)

add_library(acesms_psg STATIC third_party/acesms/src/core/audio/Psg.cpp)
target_include_directories(acesms_psg PUBLIC third_party/acesms/src)
add_library(ymfm STATIC third_party/ymfm/ymfm_opn.cpp third_party/ymfm/ymfm_adpcm.cpp
    third_party/ymfm/ymfm_ssg.cpp)
target_include_directories(ymfm SYSTEM PUBLIC third_party/ymfm)

add_library(acemd_core STATIC src/analog_audio.cpp src/audio.cpp src/cartridge.cpp src/cd_audio.cpp src/cd_controller.cpp src/cheats.cpp src/disc_image.cpp src/disc_chd.cpp src/graphics_asic.cpp
    src/machine.cpp src/mega_cd.cpp src/pad.cpp src/save_ram.cpp src/state.cpp src/vdp.cpp)
target_include_directories(acemd_core PUBLIC src)
target_include_directories(acemd_core SYSTEM PRIVATE third_party/libchdr/deps/miniz-3.1.1)
target_link_libraries(acemd_core PUBLIC ace68k_cpu acesms_z80 acesms_psg ymfm PRIVATE chdr-static miniz)

add_library(acemd_storage STATIC src/storage.cpp src/replay.cpp)
target_link_libraries(acemd_storage PUBLIC acemd_core PRIVATE sqlite)

include(CTest)
if(BUILD_TESTING)
    add_executable(acemd_m1_tests tests/m1.cpp)
    target_link_libraries(acemd_m1_tests PRIVATE acemd_core)
    add_test(NAME m1_machine COMMAND acemd_m1_tests)

    add_executable(m68000_tests third_party/ace68k/tests/m68000.cpp)
    target_link_libraries(m68000_tests PRIVATE ace68k_cpu)
    add_test(NAME m68000 COMMAND m68000_tests)
    foreach(group IN ITEMS arithmetic control extended exceptions prefetch decode division)
        add_test(NAME m68000_${group} COMMAND m68000_tests ${group})
    endforeach()

    add_executable(acemd_m2_tests tests/m2.cpp)
    target_link_libraries(acemd_m2_tests PRIVATE acemd_core)
    add_test(NAME m2_vdp COMMAND acemd_m2_tests)

    add_executable(acemd_m3_tests tests/m3.cpp)
    target_link_libraries(acemd_m3_tests PRIVATE acemd_core)
    add_test(NAME m3_pad COMMAND acemd_m3_tests pad)
    add_test(NAME m3_vdp COMMAND acemd_m3_tests vdp)
    add_test(NAME m3_machine COMMAND acemd_m3_tests machine)

    add_executable(acemd_m4_tests tests/m4.cpp)
    target_link_libraries(acemd_m4_tests PRIVATE acemd_core)
    add_test(NAME m4_audio COMMAND acemd_m4_tests audio)
    add_test(NAME m4_machine COMMAND acemd_m4_tests machine)
    add_executable(acemd_analog_audio_tests tests/analog_audio.cpp)
    target_link_libraries(acemd_analog_audio_tests PRIVATE acemd_core)
    add_test(NAME analog_audio COMMAND acemd_analog_audio_tests)
    add_executable(acesms_psg_tests third_party/acesms/tests/audio/PsgTests.cpp)
    target_link_libraries(acesms_psg_tests PRIVATE acesms_psg)
    foreach(group IN ITEMS registers tone noise area sg1000)
        add_test(NAME psg_${group} COMMAND acesms_psg_tests ${group})
    endforeach()

    add_executable(acemd_m5_tests tests/m5.cpp)
    target_link_libraries(acemd_m5_tests PRIVATE acemd_core)
    add_test(NAME m5_sram_bus COMMAND acemd_m5_tests)

    add_executable(acemd_m6_tests tests/m6.cpp)
    target_link_libraries(acemd_m6_tests PRIVATE acemd_core)
    add_test(NAME m6_machine COMMAND acemd_m6_tests)

    add_executable(acemd_m7_tests tests/m7.cpp)
    target_link_libraries(acemd_m7_tests PRIVATE acemd_core)
    add_test(NAME m7_disc COMMAND acemd_m7_tests)

    add_executable(acemd_m8_tests tests/m8.cpp)
    target_link_libraries(acemd_m8_tests PRIVATE acemd_core)
    add_test(NAME m8_audio COMMAND acemd_m8_tests)

    add_executable(acemd_m9_tests tests/m9.cpp)
    target_link_libraries(acemd_m9_tests PRIVATE acemd_core)
    add_test(NAME m9_graphics COMMAND acemd_m9_tests)

    add_executable(acemd_m10_tests tests/m10.cpp)
    target_link_libraries(acemd_m10_tests PRIVATE acemd_core)
    add_test(NAME m10_machine COMMAND acemd_m10_tests)

    include(tests/z80.cmake)
endif()
# The Windows frontend uses the WTL and ATL version verified in M0.
if(WIN32)
    option(ACEMD_BUILD_GUI "Build the WTL diagnostic window (requires C++ ATL)" ON)
    if(ACEMD_BUILD_GUI)
        configure_file(src/win32/app_version.rc.in app_version.rc @ONLY)
        add_executable(acemd WIN32 src/win32/main.cpp src/win32/presenter.cpp src/win32/audio_output.cpp
            src/win32/media_identity.cpp src/win32/state_title.rc src/win32/pad_profile.rc
            src/win32/bios_settings.cpp src/win32/bios_settings.rc src/win32/input_bindings.cpp
            src/win32/input_settings.cpp src/win32/input_settings.rc src/win32/app_icon.rc
            src/win32/cheat_dialog.cpp src/win32/cheat_dialog.rc
            "${CMAKE_CURRENT_BINARY_DIR}/app_version.rc")
        target_compile_definitions(acemd PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN NOMINMAX
            "ACEMD_PRODUCT_NAME=L\"${PROJECT_NAME}\"" "ACEMD_PRODUCT_VERSION=L\"${PROJECT_VERSION}\""
            _ATL_NO_OPENGL WINVER=0x0A00 _WIN32_WINNT=0x0A00 _WIN32_IE=0x0600)
        target_include_directories(acemd SYSTEM PRIVATE third_party/wtl/Include)
        target_link_libraries(acemd PRIVATE acemd_storage bcrypt d3d11 d3dcompiler dxgi comctl32 comdlg32 ole32 shell32 Xinput)
    endif()
endif()

add_executable(acemd_headless src/headless.cpp)
target_link_libraries(acemd_headless PRIVATE acemd_core)

if(TARGET acemd)
    set_target_properties(acemd acemd_headless PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY_RELEASE "${PROJECT_SOURCE_DIR}/out/Release")
    install(TARGETS acemd acemd_headless RUNTIME DESTINATION .)
    install(FILES docs/PACKAGE.md DESTINATION . RENAME README.md)
    install(FILES docs/USAGE.md docs/BUILD.md DESTINATION docs)
    install(FILES LICENSE THIRD_PARTY_NOTICES.md DESTINATION .)
    foreach(component IN ITEMS ace68k acesms ymfm)
        install(FILES "third_party/${component}/LICENSE" DESTINATION "licenses/${component}")
    endforeach()
    install(FILES third_party/wtl/MS-PL.txt DESTINATION licenses/wtl)
    install(FILES third_party/sqlite/PUBLIC-DOMAIN.txt DESTINATION licenses/sqlite)
    install(FILES third_party/libchdr/NOTICES.txt DESTINATION licenses/libchdr)
    set(CPACK_GENERATOR ZIP)
    set(CPACK_PACKAGE_FILE_NAME "acemd-windows-${CMAKE_VS_PLATFORM_NAME}")
    include(CPack)
endif()

if(BUILD_TESTING)
    if(TARGET acemd)
        add_executable(acemd_input_bindings_tests tests/win32_input.cpp src/win32/input_bindings.cpp)
        target_compile_definitions(acemd_input_bindings_tests PRIVATE WIN32_LEAN_AND_MEAN NOMINMAX)
        target_link_libraries(acemd_input_bindings_tests PRIVATE acemd_core Xinput)
        add_test(NAME win32_input_bindings COMMAND acemd_input_bindings_tests)
    endif()
    set(synthetic_rom "${CMAKE_CURRENT_BINARY_DIR}/m1-synthetic.bin")
    add_test(NAME m1_rom_fixture COMMAND acemd_m1_tests --write-rom "${synthetic_rom}")
    set_tests_properties(m1_rom_fixture PROPERTIES FIXTURES_SETUP m1_rom)
    add_test(NAME m1_headless COMMAND acemd_headless "${synthetic_rom}" 30001)
    set_tests_properties(m1_headless PROPERTIES FIXTURES_REQUIRED m1_rom
        PASS_REGULAR_EXPRESSION "ticks=30001 68k=stopped pc=00031c z80_pc=0009 z80_fault=0 ram0=4d")
    if(TARGET acemd)
        add_test(NAME m1_windows COMMAND acemd --smoke "${synthetic_rom}")
        set_tests_properties(m1_windows PROPERTIES FIXTURES_REQUIRED m1_rom TIMEOUT 20)
    endif()

    set(vdp_rom "${CMAKE_CURRENT_BINARY_DIR}/m2-synthetic.bin")
    set(vdp_hash "62069c3f77645525")
    add_test(NAME m2_rom_fixture COMMAND acemd_m2_tests --write-rom "${vdp_rom}")
    set_tests_properties(m2_rom_fixture PROPERTIES FIXTURES_SETUP m2_rom)
    add_test(NAME m2_headless COMMAND acemd_headless "${vdp_rom}" 1662121 --frame-hash)
    set_tests_properties(m2_headless PROPERTIES FIXTURES_REQUIRED m2_rom
        PASS_REGULAR_EXPRESSION "frame=2 size=320x224 rgba_fnv1a=${vdp_hash}"
        FAIL_REGULAR_EXPRESSION "68k=fault|z80_fault=1")
    if(TARGET acemd)
        add_test(NAME m2_windows COMMAND acemd --smoke "${vdp_rom}" "${vdp_hash}")
        set_tests_properties(m2_windows PROPERTIES FIXTURES_REQUIRED m2_rom TIMEOUT 20)
    endif()

    set(sprite_mask_rom "${CMAKE_CURRENT_BINARY_DIR}/m2-sprite-mask.bin")
    set(sprite_mask_hash "a415e6b495fbfaa5")
    add_test(NAME m2_sprite_mask_fixture COMMAND acemd_m2_tests --write-mask-rom "${sprite_mask_rom}")
    set_tests_properties(m2_sprite_mask_fixture PROPERTIES FIXTURES_SETUP m2_sprite_mask_rom)
    add_test(NAME m2_sprite_mask_headless COMMAND acemd_headless "${sprite_mask_rom}" 1662121 --frame-hash)
    set_tests_properties(m2_sprite_mask_headless PROPERTIES FIXTURES_REQUIRED m2_sprite_mask_rom
        PASS_REGULAR_EXPRESSION "frame=2 size=320x224 rgba_fnv1a=${sprite_mask_hash}"
        FAIL_REGULAR_EXPRESSION "68k=fault|z80_fault=1")
    if(TARGET acemd)
        add_test(NAME m2_sprite_mask_windows COMMAND acemd --smoke "${sprite_mask_rom}" "${sprite_mask_hash}")
        set_tests_properties(m2_sprite_mask_windows PROPERTIES FIXTURES_REQUIRED m2_sprite_mask_rom TIMEOUT 20)
    endif()

    set(window_boundary_rom "${CMAKE_CURRENT_BINARY_DIR}/m2-window-boundary.bin")
    set(window_boundary_hash "d76a98eae01a3b25")
    add_test(NAME m2_window_boundary_fixture COMMAND acemd_m2_tests --write-window-rom "${window_boundary_rom}")
    set_tests_properties(m2_window_boundary_fixture PROPERTIES FIXTURES_SETUP m2_window_boundary_rom)
    add_test(NAME m2_window_boundary_headless COMMAND acemd_headless "${window_boundary_rom}" 1662121 --frame-hash)
    set_tests_properties(m2_window_boundary_headless PROPERTIES FIXTURES_REQUIRED m2_window_boundary_rom
        PASS_REGULAR_EXPRESSION "frame=2 size=320x224 rgba_fnv1a=${window_boundary_hash}"
        FAIL_REGULAR_EXPRESSION "68k=fault|z80_fault=1")
    if(TARGET acemd)
        add_test(NAME m2_window_boundary_windows COMMAND acemd --smoke "${window_boundary_rom}" "${window_boundary_hash}")
        set_tests_properties(m2_window_boundary_windows PROPERTIES FIXTURES_REQUIRED m2_window_boundary_rom TIMEOUT 20)
    endif()

    set(sat_cache_rom "${CMAKE_CURRENT_BINARY_DIR}/m2-sat-cache.bin")
    set(sat_cache_hash "68af3fcadf263425")
    add_test(NAME m2_sat_cache_fixture COMMAND acemd_m2_tests --write-sat-rom "${sat_cache_rom}")
    set_tests_properties(m2_sat_cache_fixture PROPERTIES FIXTURES_SETUP m2_sat_cache_rom)
    add_test(NAME m2_sat_cache_headless COMMAND acemd_headless "${sat_cache_rom}" 1662121 --frame-hash)
    set_tests_properties(m2_sat_cache_headless PROPERTIES FIXTURES_REQUIRED m2_sat_cache_rom
        PASS_REGULAR_EXPRESSION "frame=2 size=320x224 rgba_fnv1a=${sat_cache_hash}"
        FAIL_REGULAR_EXPRESSION "68k=fault|z80_fault=1")
    if(TARGET acemd)
        add_test(NAME m2_sat_cache_windows COMMAND acemd --smoke "${sat_cache_rom}" "${sat_cache_hash}")
        set_tests_properties(m2_sat_cache_windows PROPERTIES FIXTURES_REQUIRED m2_sat_cache_rom TIMEOUT 20)
    endif()

    set(vram_read_rom "${CMAKE_CURRENT_BINARY_DIR}/m2-vram-read.bin")
    set(vram_read_hash "e41f6da8ef6c3325")
    add_test(NAME m2_vram_read_fixture COMMAND acemd_m2_tests --write-read-rom "${vram_read_rom}")
    set_tests_properties(m2_vram_read_fixture PROPERTIES FIXTURES_SETUP m2_vram_read_rom)
    add_test(NAME m2_vram_read_headless COMMAND acemd_headless "${vram_read_rom}" 1662121 --frame-hash)
    set_tests_properties(m2_vram_read_headless PROPERTIES FIXTURES_REQUIRED m2_vram_read_rom
        PASS_REGULAR_EXPRESSION "frame=2 size=320x224 rgba_fnv1a=${vram_read_hash}"
        FAIL_REGULAR_EXPRESSION "68k=fault|z80_fault=1")
    if(TARGET acemd)
        add_test(NAME m2_vram_read_windows COMMAND acemd --smoke "${vram_read_rom}" "${vram_read_hash}")
        set_tests_properties(m2_vram_read_windows PROPERTIES FIXTURES_REQUIRED m2_vram_read_rom TIMEOUT 20)
    endif()

    set(m3_rom "${CMAKE_CURRENT_BINARY_DIR}/m3-synthetic.bin")
    add_test(NAME m3_rom_fixture COMMAND acemd_m3_tests --write-rom "${m3_rom}")
    set_tests_properties(m3_rom_fixture PROPERTIES FIXTURES_SETUP m3_rom)
    add_test(NAME m3_headless COMMAND acemd_headless "${m3_rom}" 900000)
    set_tests_properties(m3_headless PROPERTIES FIXTURES_REQUIRED m3_rom
        PASS_REGULAR_EXPRESSION "ticks=900000 68k=stopped .*z80_fault=0 ram0=a5")
    if(TARGET acemd)
        add_test(NAME m3_windows_input COMMAND acemd --smoke-input "${m3_rom}")
        set_tests_properties(m3_windows_input PROPERTIES FIXTURES_REQUIRED m3_rom TIMEOUT 20)
    endif()

    set(m4_rom "${CMAKE_CURRENT_BINARY_DIR}/m4-synthetic.bin")
    add_test(NAME m4_rom_fixture COMMAND acemd_m4_tests --write-rom "${m4_rom}")
    set_tests_properties(m4_rom_fixture PROPERTIES FIXTURES_SETUP m4_rom)
    add_test(NAME cartridge_zip_headless COMMAND "${CMAKE_COMMAND}"
        "-DHEADLESS=$<TARGET_FILE:acemd_headless>" "-DFIRST_ROM=${synthetic_rom}" "-DSECOND_ROM=${m4_rom}"
        "-DFIXTURE_DIR=${CMAKE_CURRENT_BINARY_DIR}/zip-fixture" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/cartridge_zip.cmake")
    set_tests_properties(cartridge_zip_headless PROPERTIES FIXTURES_REQUIRED "m1_rom;m4_rom")
    add_test(NAME m4_headless COMMAND "${CMAKE_COMMAND}"
        "-DHEADLESS=$<TARGET_FILE:acemd_headless>" "-DROM=${m4_rom}"
        "-DWAV=${CMAKE_CURRENT_BINARY_DIR}/m4-synthetic.wav" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/m4_wav.cmake")
    set_tests_properties(m4_headless PROPERTIES FIXTURES_REQUIRED m4_rom)
    if(TARGET acemd)
        add_test(NAME m4_windows_audio COMMAND acemd --smoke-audio "${m4_rom}")
        set_tests_properties(m4_windows_audio PROPERTIES FIXTURES_REQUIRED m4_rom TIMEOUT 20)
    endif()

    set(m5_rom "${CMAKE_CURRENT_BINARY_DIR}/m5-synthetic.bin")
    add_test(NAME m5_rom_fixture COMMAND acemd_m5_tests --write-rom "${m5_rom}")
    set_tests_properties(m5_rom_fixture PROPERTIES FIXTURES_SETUP m5_rom)
    add_test(NAME m5_headless COMMAND "${CMAKE_COMMAND}"
        "-DHEADLESS=$<TARGET_FILE:acemd_headless>" "-DROM=${m5_rom}"
        "-DDIR=${CMAKE_CURRENT_BINARY_DIR}/m5-headless" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/m5_save.cmake")
    set_tests_properties(m5_headless PROPERTIES FIXTURES_REQUIRED m5_rom)
    if(TARGET acemd)
        add_test(NAME m5_windows_sram COMMAND "${CMAKE_COMMAND}"
            "-DGUI=$<TARGET_FILE:acemd>" "-DROM=${m5_rom}"
            "-DDIR=${CMAKE_CURRENT_BINARY_DIR}/m5-gui" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/m5_save.cmake")
        set_tests_properties(m5_windows_sram PROPERTIES FIXTURES_REQUIRED m5_rom TIMEOUT 20)
    endif()

    set(m6_bios "${CMAKE_CURRENT_BINARY_DIR}/m6-synthetic.bin")
    add_test(NAME m6_bios_fixture COMMAND acemd_m6_tests --write-bios "${m6_bios}")
    set_tests_properties(m6_bios_fixture PROPERTIES FIXTURES_SETUP m6_bios)
    add_test(NAME m6_headless COMMAND acemd_headless --bios "${m6_bios}" 900000)
    set_tests_properties(m6_headless PROPERTIES FIXTURES_REQUIRED m6_bios
        PASS_REGULAR_EXPRESSION "sub_pc=[0-9a-f]+ main_flags=91 sub_flags=77 sub_cycles=[1-9][0-9]* .*sub_fault=0"
        FAIL_REGULAR_EXPRESSION "68k=fault|z80_fault=1")

    set(ACEMD_TEST_CD_BIOS "" CACHE FILEPATH "Local Mega CD BIOS for the optional M6 Windows test")
    if(TARGET acemd AND ACEMD_TEST_CD_BIOS)
        add_test(NAME m6_windows_bios COMMAND acemd --smoke-bios "${ACEMD_TEST_CD_BIOS}")
        set_tests_properties(m6_windows_bios PROPERTIES TIMEOUT 20 RUN_SERIAL TRUE)
    endif()

    set(m8_dir "${CMAKE_CURRENT_BINARY_DIR}/m8-fixture")
    add_test(NAME m8_audio_fixture COMMAND acemd_m8_tests --write-fixture "${m8_dir}")
    set_tests_properties(m8_audio_fixture PROPERTIES FIXTURES_SETUP m8_audio_media)
    add_test(NAME m8_headless COMMAND acemd_headless --bios "${m8_dir}/audio-bios.bin" 26846587
        --disc "${m8_dir}/audio.cue" --wav "${m8_dir}/host.wav")
    set_tests_properties(m8_headless PROPERTIES FIXTURES_REQUIRED m8_audio_media
        PASS_REGULAR_EXPRESSION "cd_dma_bytes=3"
        FAIL_REGULAR_EXPRESSION "68k=fault|z80_fault=1|sub_fault=1")
    if(TARGET acemd)
        add_test(NAME m8_windows_audio COMMAND acemd --smoke-cd-audio "${m8_dir}/audio-bios.bin" "${m8_dir}/audio.cue")
        set_tests_properties(m8_windows_audio PROPERTIES FIXTURES_REQUIRED m8_audio_media TIMEOUT 20 RUN_SERIAL TRUE)
    endif()

    set(m10_bios "${CMAKE_CURRENT_BINARY_DIR}/m10-synthetic.bin")
    add_test(NAME m10_bios_fixture COMMAND acemd_m10_tests --write-bios "${m10_bios}")
    set_tests_properties(m10_bios_fixture PROPERTIES FIXTURES_SETUP m10_bios)
    add_test(NAME m10_headless_bram COMMAND "${CMAKE_COMMAND}" "-DHEADLESS=$<TARGET_FILE:acemd_headless>"
        "-DFIXTURE=${m10_bios}" "-DDIR=${CMAKE_CURRENT_BINARY_DIR}/m10-bram" -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/m10_bram.cmake")
    set_tests_properties(m10_headless_bram PROPERTIES FIXTURES_REQUIRED m10_bios)

    add_executable(acemd_m11_tests tests/m11.cpp)
    target_link_libraries(acemd_m11_tests PRIVATE acemd_storage sqlite)
    add_test(NAME m11_storage_state_chd COMMAND acemd_m11_tests "${m5_rom}" "${m10_bios}"
        "${CMAKE_CURRENT_BINARY_DIR}/m11" "${m4_rom}" "${m8_dir}")
    set_tests_properties(m11_storage_state_chd PROPERTIES FIXTURES_REQUIRED "m5_rom;m10_bios;m4_rom;m8_audio_media")
endif()
