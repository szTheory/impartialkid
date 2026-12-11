# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.25)
project(impartialkid VERSION 0.1.0 LANGUAGES C)

include(CTest)

option(IMPARTIALKID_ENABLE_LIBFUTURO
    "Build the pinned libfuturo profile integration" OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

function(ik_enable_warnings target)
    if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic -Werror)
    elseif(MSVC)
        target_compile_options(${target} PRIVATE /W4 /WX)
    endif()
endfunction()

add_library(impartialkid_machine STATIC src/machine.c)
set_target_properties(impartialkid_machine PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(impartialkid_machine PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/include")
ik_enable_warnings(impartialkid_machine)

add_executable(impartialkid-diagnostic diagnostics/runner.c)
target_link_libraries(impartialkid-diagnostic PRIVATE impartialkid_machine)
ik_enable_warnings(impartialkid-diagnostic)

add_executable(diagnostic_devices tests/diagnostic_devices.c)
target_link_libraries(diagnostic_devices PRIVATE impartialkid_machine)
ik_enable_warnings(diagnostic_devices)

if(IMPARTIALKID_ENABLE_LIBFUTURO)
    include(cmake/libfuturo.cmake)
endif()

set(IK_MUTANT_DIR "${CMAKE_CURRENT_BINARY_DIR}/negative-control")
set(IK_MUTANT_SOURCE "${IK_MUTANT_DIR}/machine.c")
file(MAKE_DIRECTORY "${IK_MUTANT_DIR}")
execute_process(
    COMMAND "${CMAKE_COMMAND}"
        "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/src/machine.c"
        "-DMUTANT_SOURCE=${IK_MUTANT_SOURCE}"
        -DTRANSFORM_ONLY=ON
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/negative_control.cmake"
    RESULT_VARIABLE IK_MUTANT_GENERATE_STATUS
    OUTPUT_VARIABLE IK_MUTANT_GENERATE_OUTPUT
    ERROR_VARIABLE IK_MUTANT_GENERATE_ERROR
)
if(NOT IK_MUTANT_GENERATE_STATUS EQUAL 0)
    message(FATAL_ERROR
        "Could not create the isolated ISAR mutant: ${IK_MUTANT_GENERATE_OUTPUT}${IK_MUTANT_GENERATE_ERROR}")
endif()
add_executable(diagnostic_devices_mutant EXCLUDE_FROM_ALL
    tests/diagnostic_devices.c "${IK_MUTANT_SOURCE}")
target_include_directories(diagnostic_devices_mutant PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/include")
ik_enable_warnings(diagnostic_devices_mutant)

set(IK_FIXTURE "${CMAKE_CURRENT_BINARY_DIR}/channel-f.ikd")
add_custom_command(
    OUTPUT "${IK_FIXTURE}"
    COMMAND impartialkid-diagnostic --write-fixture "${IK_FIXTURE}"
    DEPENDS impartialkid-diagnostic
    COMMENT "Writing generated Channel F diagnostic fixture"
    VERBATIM
)
add_custom_target(impartialkid_fixture ALL DEPENDS "${IK_FIXTURE}")

if(BUILD_TESTING)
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
            "-DSOURCE_FILE=${CMAKE_CURRENT_SOURCE_DIR}/src/machine.c"
            "-DMUTANT_SOURCE=${IK_MUTANT_SOURCE}"
            "-DROOT_BINARY_DIR=${CMAKE_CURRENT_BINARY_DIR}"
            "-DFIXTURE=${IK_FIXTURE}"
            "-DMUTANT_EXECUTABLE=$<TARGET_FILE:diagnostic_devices_mutant>"
            -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/negative_control.cmake"
    )
    set_tests_properties(machine_rule_negative_control PROPERTIES
        DEPENDS "diagnostic_devices")

    if(IMPARTIALKID_ENABLE_LIBFUTURO)
        set(IK_REQUIRED_LIBFUTURO_TESTS
            libfuturo_source libfuturo_relocated libfuturo_content_contract)
        string(REPLACE ";" "\n" IK_REQUIRED_LIBFUTURO_TESTS_LINES
            "${IK_REQUIRED_LIBFUTURO_TESTS}")
        file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/required-libfuturo-tests.txt"
            "${IK_REQUIRED_LIBFUTURO_TESTS_LINES}\n")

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
    endif()
endif()
