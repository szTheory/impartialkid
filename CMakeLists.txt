# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.25)
project(impartialkid VERSION 0.1.0 LANGUAGES C)

include(CTest)
include(GNUInstallDirs)

option(IMPARTIALKID_ENABLE_LIBFUTURO
    "Build the pinned libfuturo profile integration" OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

function(ik_enable_warnings target)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    elseif(MSVC)
        # C4310 flags the intended (uint8_t)~MASK casts. C4701 cannot follow status
        # guards; GCC and Clang still check this code with warnings as errors.
        target_compile_options(${target} PRIVATE /W4 /WX /wd4310 /wd4701)
        # Standard C file IO is intended; MSVC otherwise fails it as deprecated.
        target_compile_definitions(${target} PRIVATE _CRT_SECURE_NO_WARNINGS)
    endif()
endfunction()

add_library(impartialkid_machine STATIC src/machine.c)
set_target_properties(impartialkid_machine PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(impartialkid_machine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
ik_enable_warnings(impartialkid_machine)

add_executable(impartialkid-diagnostic diagnostics/runner.c)
target_link_libraries(impartialkid-diagnostic PRIVATE impartialkid_machine)
ik_enable_warnings(impartialkid-diagnostic)

add_library(impartialkid_libretro SHARED src/host/libretro/core.c)
target_include_directories(impartialkid_libretro PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libretro")
target_link_libraries(impartialkid_libretro PRIVATE impartialkid_machine)
set_target_properties(impartialkid_libretro PROPERTIES
    PREFIX ""
    OUTPUT_NAME "impartialkid_libretro")
ik_enable_warnings(impartialkid_libretro)

if(IMPARTIALKID_ENABLE_LIBFUTURO)
    include(cmake/libfuturo.cmake)
endif()

set(IK_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/channel-f.ikd")
add_custom_command(
    OUTPUT "${IK_FIXTURE}"
    COMMAND impartialkid-diagnostic --write-fixture "${IK_FIXTURE}"
    DEPENDS impartialkid-diagnostic
    COMMENT "Writing generated Channel F diagnostic fixture"
    VERBATIM
)
add_custom_target(impartialkid_fixture ALL DEPENDS "${IK_FIXTURE}")

set(IK_DIAGNOSTIC_COMPONENT diagnostic)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND
   CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
    install(TARGETS impartialkid_libretro
        LIBRARY DESTINATION lib
            COMPONENT linux-candidate
        RUNTIME DESTINATION lib
            COMPONENT linux-candidate)
    install(FILES impartialkid_libretro.info
        DESTINATION lib
        COMPONENT linux-candidate)
    install(FILES LICENSE
        DESTINATION .
        COMPONENT linux-candidate)
    install(FILES third_party/libretro/libretro.h
        DESTINATION THIRD-PARTY-NOTICES
        COMPONENT linux-candidate)
    install(FILES
        docs/channel-f-ntsc.md
        docs/steam-deck.md
        docs/es-de-channelf.xml
        DESTINATION docs
        COMPONENT linux-candidate)
    install(FILES tools/setup-steam-deck.py
        DESTINATION tools
        COMPONENT linux-candidate)
endif()

install(TARGETS impartialkid-diagnostic
    RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}"
    COMPONENT "${IK_DIAGNOSTIC_COMPONENT}")
install(TARGETS impartialkid_libretro
    LIBRARY DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        COMPONENT "${IK_DIAGNOSTIC_COMPONENT}"
    RUNTIME DESTINATION "${CMAKE_INSTALL_LIBDIR}"
        COMPONENT "${IK_DIAGNOSTIC_COMPONENT}")
install(FILES "${IK_FIXTURE}"
    DESTINATION "${CMAKE_INSTALL_DATADIR}/impartialkid/diagnostic"
    COMPONENT "${IK_DIAGNOSTIC_COMPONENT}")
install(FILES LICENSE third_party/libretro/libretro.h
    DESTINATION "${CMAKE_INSTALL_DATADIR}/licenses/impartialkid"
    COMPONENT "${IK_DIAGNOSTIC_COMPONENT}")

if(BUILD_TESTING)
    add_executable(diagnostic_devices tests/diagnostic_devices.c)
    target_link_libraries(diagnostic_devices PRIVATE impartialkid_machine)
    ik_enable_warnings(diagnostic_devices)

    add_executable(channel_f_machine tests/channel_f_machine.c)
    target_link_libraries(channel_f_machine PRIVATE impartialkid_machine)
    ik_enable_warnings(channel_f_machine)
    add_test(NAME channel_f_f8 COMMAND channel_f_machine)
    add_test(NAME channel_f_devices COMMAND channel_f_machine --devices)

    add_executable(machine_state tests/machine_state.c)
    target_link_libraries(machine_state PRIVATE impartialkid_machine)
    ik_enable_warnings(machine_state)
    add_test(NAME machine_state COMMAND machine_state)

    # Sanitized deterministic loader fuzz. It builds the codec source directly
    # so the sanitizer flags stay scoped to this target only.
    add_executable(machine_state_fuzz tests/machine_state.c src/machine.c)
    target_include_directories(machine_state_fuzz PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include")
    ik_enable_warnings(machine_state_fuzz)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(machine_state_fuzz PRIVATE
            -fsanitize=address,undefined -fno-sanitize-recover=all
            -fno-omit-frame-pointer -g)
        target_link_options(machine_state_fuzz PRIVATE
            -fsanitize=address,undefined -fno-sanitize-recover=all)
    endif()
    add_test(NAME state_fuzz COMMAND machine_state_fuzz --fuzz)
    set_tests_properties(state_fuzz PROPERTIES TIMEOUT 180)

    add_executable(libretro_abi tests/libretro_abi.c)
    target_include_directories(libretro_abi PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libretro"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro")
    target_compile_definitions(libretro_abi PRIVATE IK_CHANNEL_F_TEST_IDENTITIES=1)
    target_link_libraries(libretro_abi PRIVATE impartialkid_machine ${CMAKE_DL_LIBS})
    ik_enable_warnings(libretro_abi)

    # Catalog-wide admission sweep. It iterates only the generated arrays and
    # deliberately does not define IK_CHANNEL_F_TEST_IDENTITIES.
    add_executable(channel_f_catalog tests/channel_f_catalog.c)
    target_include_directories(channel_f_catalog PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro")
    target_link_libraries(channel_f_catalog PRIVATE impartialkid_machine)
    ik_enable_warnings(channel_f_catalog)
    add_test(NAME channel_f_catalog COMMAND channel_f_catalog)
    set_tests_properties(channel_f_catalog PROPERTIES TIMEOUT 120)

    add_library(impartialkid_libretro_test SHARED src/host/libretro/core.c)
    target_include_directories(impartialkid_libretro_test PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libretro")
    target_compile_definitions(impartialkid_libretro_test PRIVATE
        IK_CHANNEL_F_TEST_IDENTITIES=1)
    target_link_libraries(impartialkid_libretro_test PRIVATE impartialkid_machine)
    set_target_properties(impartialkid_libretro_test PROPERTIES
        PREFIX ""
        OUTPUT_NAME "impartialkid_libretro_test")
    ik_enable_warnings(impartialkid_libretro_test)

    set(IK_MUTANT_DIR "${CMAKE_CURRENT_BINARY_DIR}/negative-control")
    set(IK_MUTANT_SOURCE "${IK_MUTANT_DIR}/machine.c")
    add_custom_command(
        OUTPUT "${IK_MUTANT_SOURCE}"
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/src/machine.c"
            "-DMUTANT_SOURCE=${IK_MUTANT_SOURCE}"
            -DTRANSFORM_ONLY=ON
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/negative_control.cmake"
        DEPENDS src/machine.c tests/negative_control.cmake
        COMMENT "Generating the isolated ISAR mutant"
        VERBATIM
    )
    add_executable(diagnostic_devices_mutant
        tests/diagnostic_devices.c "${IK_MUTANT_SOURCE}")
    target_include_directories(diagnostic_devices_mutant PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include")
    ik_enable_warnings(diagnostic_devices_mutant)

    add_test(
        NAME f8_reset_cart
        COMMAND "${CMAKE_COMMAND}"
            "-DRUNNER=$<TARGET_FILE:impartialkid-diagnostic>"
            "-DFIXTURE=${IK_FIXTURE}"
            "-DTEST_TMP=${CMAKE_CURRENT_BINARY_DIR}/tests"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/f8_reset_cart.cmake"
    )
    add_test(NAME diagnostic_devices COMMAND diagnostic_devices --device "${IK_FIXTURE}")
    add_test(NAME diagnostic_replay COMMAND diagnostic_devices --replay "${IK_FIXTURE}")
    add_test(NAME machine_rule_negative_control
        COMMAND "${CMAKE_COMMAND}"
            "-DPRODUCTION_EXECUTABLE=$<TARGET_FILE:diagnostic_devices>"
            "-DFIXTURE=${IK_FIXTURE}"
            "-DMUTANT_EXECUTABLE=$<TARGET_FILE:diagnostic_devices_mutant>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/negative_control.cmake"
    )
    set_tests_properties(machine_rule_negative_control PROPERTIES
        DEPENDS "diagnostic_devices")

    # Omitted-field mutant: one state field-list entry is rewritten to a
    # constant zero, and the mid-run equality test must notice the loss.
    set(IK_STATE_MUTANT_DIR "${CMAKE_CURRENT_BINARY_DIR}/negative-control")
    set(IK_STATE_MUTANT_SOURCE "${IK_STATE_MUTANT_DIR}/machine_state.c")
    add_custom_command(
        OUTPUT "${IK_STATE_MUTANT_SOURCE}"
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/src/machine.c"
            "-DMUTANT_SOURCE=${IK_STATE_MUTANT_SOURCE}"
            -DTRANSFORM_ONLY=ON
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/state_negative_control.cmake"
        DEPENDS src/machine.c tests/state_negative_control.cmake
        COMMENT "Generating the omitted-field state mutant"
        VERBATIM
    )
    add_executable(machine_state_mutant
        tests/machine_state.c "${IK_STATE_MUTANT_SOURCE}")
    target_include_directories(machine_state_mutant PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include")
    ik_enable_warnings(machine_state_mutant)

    add_test(NAME state_negative_control
        COMMAND "${CMAKE_COMMAND}"
            "-DPRODUCTION_EXECUTABLE=$<TARGET_FILE:machine_state>"
            "-DMUTANT_EXECUTABLE=$<TARGET_FILE:machine_state_mutant>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/state_negative_control.cmake")
    set_tests_properties(state_negative_control PROPERTIES
        DEPENDS "machine_state")

    # One-run input delay mutant: the real core.c is rewritten into the build
    # tree so the diagnostic input arrives one run late. The IKD1 guest samples
    # input only in its first frame, so the frame-index assertion must fail.
    set(IK_LATENCY_MUTANT_DIR "${CMAKE_CURRENT_BINARY_DIR}/latency-negative-control")
    set(IK_LATENCY_MUTANT_SOURCE "${IK_LATENCY_MUTANT_DIR}/core.c")
    add_custom_command(
        OUTPUT "${IK_LATENCY_MUTANT_SOURCE}"
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro/core.c"
            "-DMUTANT_SOURCE=${IK_LATENCY_MUTANT_SOURCE}"
            -DTRANSFORM_ONLY=ON
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/latency_negative_control.cmake"
        DEPENDS src/host/libretro/core.c tests/latency_negative_control.cmake
        COMMENT "Generating the one-run-delayed input mutant"
        VERBATIM
    )
    add_library(impartialkid_libretro_latency_mutant SHARED
        "${IK_LATENCY_MUTANT_SOURCE}")
    target_include_directories(impartialkid_libretro_latency_mutant PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro"
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/libretro")
    target_compile_definitions(impartialkid_libretro_latency_mutant PRIVATE
        IK_CHANNEL_F_TEST_IDENTITIES=1)
    target_link_libraries(impartialkid_libretro_latency_mutant PRIVATE
        impartialkid_machine)
    set_target_properties(impartialkid_libretro_latency_mutant PROPERTIES
        PREFIX ""
        OUTPUT_NAME "impartialkid_libretro_latency_mutant")
    ik_enable_warnings(impartialkid_libretro_latency_mutant)

    add_test(NAME libretro_abi
        COMMAND libretro_abi "$<TARGET_FILE:impartialkid_libretro>" "${IK_FIXTURE}")
    set_tests_properties(libretro_abi PROPERTIES TIMEOUT 120)

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/channel-f-no-content")
    add_test(NAME channel_f_no_content
        COMMAND libretro_abi --channel-f-no-content
            "$<TARGET_FILE:impartialkid_libretro>"
            "$<TARGET_FILE:impartialkid_libretro_test>"
            "${CMAKE_CURRENT_BINARY_DIR}/tests/channel-f-no-content")
    set_tests_properties(channel_f_no_content PROPERTIES TIMEOUT 120)

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/production-media-refusal")
    add_test(NAME production_media_refusal
        COMMAND libretro_abi --production-media-refusal
            "$<TARGET_FILE:impartialkid_libretro>"
            "${CMAKE_CURRENT_BINARY_DIR}/tests/production-media-refusal")
    set_tests_properties(production_media_refusal PROPERTIES TIMEOUT 120)

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/latency-contract")
    add_test(NAME latency_contract
        COMMAND libretro_abi --latency-contract
            "$<TARGET_FILE:impartialkid_libretro_test>"
            "${IK_FIXTURE}"
            "${CMAKE_CURRENT_BINARY_DIR}/tests/latency-contract")
    set_tests_properties(latency_contract PROPERTIES TIMEOUT 180)

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/latency-negative-control")
    add_test(NAME latency_negative_control
        COMMAND "${CMAKE_COMMAND}"
            "-DHARNESS=$<TARGET_FILE:libretro_abi>"
            "-DPRODUCTION_MODULE=$<TARGET_FILE:impartialkid_libretro_test>"
            "-DMUTANT_MODULE=$<TARGET_FILE:impartialkid_libretro_latency_mutant>"
            "-DFIXTURE=${IK_FIXTURE}"
            "-DTEST_DIRECTORY=${CMAKE_CURRENT_BINARY_DIR}/tests/latency-negative-control"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/latency_negative_control.cmake")
    set_tests_properties(latency_negative_control PROPERTIES
        DEPENDS "latency_contract"
        TIMEOUT 180)

    file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests/catalog-load-path")
    add_test(NAME catalog_load_path
        COMMAND libretro_abi --catalog-load-path
            "$<TARGET_FILE:impartialkid_libretro_test>"
            "${CMAKE_CURRENT_BINARY_DIR}/tests/catalog-load-path")
    set_tests_properties(catalog_load_path PROPERTIES TIMEOUT 180)

    # Empty-catalog-table mutant: the generated standard count macro is
    # rewritten to 0u in the build tree. Both generated headers are copied into
    # the mutant directory so the quoted includes resolve to the mutant header
    # beside them, and both are listed as target sources so CMake runs the
    # custom command before compiling.
    set(IK_CATALOG_MUTANT_DIR "${CMAKE_CURRENT_BINARY_DIR}/catalog-negative-control")
    set(IK_CATALOG_MUTANT_HEADER "${IK_CATALOG_MUTANT_DIR}/channel_f_catalog.h")
    set(IK_CATALOG_MUTANT_MEDIA "${IK_CATALOG_MUTANT_DIR}/channel_f_media.h")
    add_custom_command(
        OUTPUT "${IK_CATALOG_MUTANT_HEADER}" "${IK_CATALOG_MUTANT_MEDIA}"
        COMMAND "${CMAKE_COMMAND}"
            "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro/channel_f_catalog.h"
            "-DMUTANT_SOURCE=${IK_CATALOG_MUTANT_HEADER}"
            -DTRANSFORM_ONLY=ON
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/catalog_negative_control.cmake"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different
            "${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro/channel_f_media.h"
            "${IK_CATALOG_MUTANT_MEDIA}"
        DEPENDS
            src/host/libretro/channel_f_catalog.h
            src/host/libretro/channel_f_media.h
            tests/catalog_negative_control.cmake
        COMMENT "Generating the empty-catalog-table mutant"
        VERBATIM
    )
    add_executable(channel_f_catalog_mutant
        tests/channel_f_catalog.c
        "${IK_CATALOG_MUTANT_HEADER}"
        "${IK_CATALOG_MUTANT_MEDIA}")
    target_include_directories(channel_f_catalog_mutant PRIVATE
        "${IK_CATALOG_MUTANT_DIR}"
        "${CMAKE_CURRENT_SOURCE_DIR}/include"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/host/libretro")
    target_link_libraries(channel_f_catalog_mutant PRIVATE impartialkid_machine)
    ik_enable_warnings(channel_f_catalog_mutant)

    add_test(NAME catalog_negative_control
        COMMAND "${CMAKE_COMMAND}"
            "-DPRODUCTION_EXECUTABLE=$<TARGET_FILE:channel_f_catalog>"
            "-DMUTANT_EXECUTABLE=$<TARGET_FILE:channel_f_catalog_mutant>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/catalog_negative_control.cmake")
    set_tests_properties(catalog_negative_control PROPERTIES
        DEPENDS "channel_f_catalog"
        TIMEOUT 120)

    if(IMPARTIALKID_ENABLE_LIBFUTURO)
        add_executable(libfuturo_source tests/libfuturo_consumer/main.c)
        target_link_libraries(libfuturo_source PRIVATE libfuturo::libfuturo)
        ik_enable_warnings(libfuturo_source)
        add_dependencies(libfuturo_source impartialkid_fixture)
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/tests")
        add_test(NAME libfuturo_source
            COMMAND libfuturo_source "${IK_FIXTURE}"
                "${CMAKE_CURRENT_BINARY_DIR}/tests/libfuturo-source.result")

        add_test(NAME libfuturo_relocated
            COMMAND "${CMAKE_COMMAND}"
                "-DCMAKE_COMMAND=${CMAKE_COMMAND}"
                "-DSDK_BINARY_DIR=${CMAKE_BINARY_DIR}/libfuturo-build"
                "-DSDK_SOURCE_DIR=${CMAKE_BINARY_DIR}/libfuturo-source"
                "-DCONSUMER_SOURCE_DIR=${CMAKE_SOURCE_DIR}/tests/libfuturo_consumer"
                "-DPROJECT_FIXTURE=${IK_FIXTURE}"
                "-DSOURCE_RESULT=${CMAKE_CURRENT_BINARY_DIR}/tests/libfuturo-source.result"
                "-DRELOCATION_TEST_DIR=${CMAKE_CURRENT_BINARY_DIR}/tests/libfuturo-relocated-run"
                "-DRELOCATION_EVIDENCE=${CMAKE_CURRENT_BINARY_DIR}/libfuturo-package-resolution.txt"
                "-DPLAN_BUILD_DIR=${CMAKE_BINARY_DIR}"
                -P "${CMAKE_SOURCE_DIR}/tests/libfuturo_relocated.cmake")

        add_executable(libfuturo_content_contract
            tests/libfuturo_content_contract.c)
        target_link_libraries(libfuturo_content_contract PRIVATE libfuturo::libfuturo)
        ik_enable_warnings(libfuturo_content_contract)
        add_dependencies(libfuturo_content_contract impartialkid_fixture)
        add_test(NAME libfuturo_content_contract
            COMMAND libfuturo_content_contract "${IK_FIXTURE}")

        set_tests_properties(libfuturo_source PROPERTIES FIXTURES_SETUP ik_lf_result)
        set_tests_properties(libfuturo_relocated PROPERTIES FIXTURES_REQUIRED ik_lf_result)
    endif()

    add_test(NAME staged_diagnostic
        COMMAND "${CMAKE_COMMAND}"
            "-DCMAKE_COMMAND=${CMAKE_COMMAND}"
            "-DBUILD_DIR=${CMAKE_BINARY_DIR}"
            "-DSOURCE_DIR=${CMAKE_SOURCE_DIR}"
            "-DPREFIX=${CMAKE_CURRENT_BINARY_DIR}/tests/staged-diagnostic-prefix"
            "-DBUILT_RUNNER_PATH=$<TARGET_FILE:impartialkid-diagnostic>"
            "-DRUNNER_NAME=$<TARGET_FILE_NAME:impartialkid-diagnostic>"
            "-DBUILT_MODULE_PATH=$<TARGET_FILE:impartialkid_libretro>"
            "-DMODULE_NAME=$<TARGET_FILE_NAME:impartialkid_libretro>"
            "-DINSTALL_BINDIR=${CMAKE_INSTALL_BINDIR}"
            "-DINSTALL_LIBDIR=${CMAKE_INSTALL_LIBDIR}"
            "-DINSTALL_DATADIR=${CMAKE_INSTALL_DATADIR}"
            "-DHARNESS=$<TARGET_FILE:libretro_abi>"
            "-DBUILT_FIXTURE_PATH=${IK_FIXTURE}"
            "-DEVIDENCE_FILE=${CMAKE_CURRENT_BINARY_DIR}/tests/staged-diagnostic-evidence.txt"
            "-DSOURCE_IDENTITY=${IK_SOURCE_IDENTITY}"
            "-DCMAKE_VERSION=${CMAKE_VERSION}"
            "-DC_COMPILER=${CMAKE_C_COMPILER}"
            "-DC_COMPILER_ID=${CMAKE_C_COMPILER_ID}"
            "-DC_COMPILER_VERSION=${CMAKE_C_COMPILER_VERSION}"
            "-DLIBFUTURO_REVISION=ee59aae281ff2d21a157c5aa2377197994fec559"
            "-DNESTURBATOR_REVISION=2338608ab184f040620a30d17756f5e06a42d4e3"
            "-DLIBRETRO_HEADER_REVISION=ae22debd425c33fe355ac2e51d9a140d7e8b3fa6"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/staged_diagnostic.cmake")
    set_tests_properties(staged_diagnostic PROPERTIES TIMEOUT 180)

    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    add_test(NAME setup_steam_deck
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/setup_steam_deck.py)
    # Its kill sweeps took 94 s on a loaded Mac and passed 120 s in a parallel run.
    set_tests_properties(setup_steam_deck PROPERTIES TIMEOUT 300)

    add_test(NAME promote_rehearsal
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/promote_rehearsal.py)
    set_tests_properties(promote_rehearsal PROPERTIES TIMEOUT 120)

    add_test(NAME native_boot_trace
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/trace_channel_f_boot.py
            $<TARGET_FILE:impartialkid_libretro>)
    set_tests_properties(native_boot_trace PROPERTIES TIMEOUT 120)

    add_test(NAME retail_boot_checks
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/retail_boot_checks.py
            $<TARGET_FILE:impartialkid_libretro>)
    set_tests_properties(retail_boot_checks PROPERTIES TIMEOUT 120)

    add_test(NAME channel_f_catalog_drift
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/channel_f_catalog_drift.py)
    set_tests_properties(channel_f_catalog_drift PROPERTIES TIMEOUT 120)

    add_test(NAME replay_batch
        COMMAND ${Python3_EXECUTABLE} -B
            ${CMAKE_CURRENT_SOURCE_DIR}/tests/replay_batch.py)
    set_tests_properties(replay_batch PROPERTIES TIMEOUT 120)

    set(IK_REQUIRED_TESTS
        channel_f_f8 channel_f_devices f8_reset_cart diagnostic_devices diagnostic_replay
        machine_rule_negative_control libretro_abi channel_f_no_content
        production_media_refusal staged_diagnostic setup_steam_deck promote_rehearsal
        native_boot_trace retail_boot_checks machine_state
        state_fuzz state_negative_control
        latency_contract latency_negative_control
        channel_f_catalog channel_f_catalog_drift catalog_negative_control
        catalog_load_path replay_batch)
    if(IMPARTIALKID_ENABLE_LIBFUTURO)
        list(APPEND IK_REQUIRED_TESTS
            libfuturo_source libfuturo_relocated libfuturo_content_contract)
    endif()
    string(REPLACE ";" "\n" IK_REQUIRED_TESTS_LINES "${IK_REQUIRED_TESTS}")
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/required-tests.txt"
        "${IK_REQUIRED_TESTS_LINES}\n")
endif()
