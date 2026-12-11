# SPDX-License-Identifier: Apache-2.0
if(NOT DEFINED SOURCE_FILE OR NOT DEFINED MUTANT_SOURCE)
    message(FATAL_ERROR "SOURCE_FILE and MUTANT_SOURCE are required")
endif()

set(original_rule "return (uint8_t)((isar & 0x38u) | ((isar + 1u) & 0x07u));")
set(mutated_rule "return (uint8_t)((isar + 1u) & 0x3fu);")
file(READ "${SOURCE_FILE}" source_text)
string(FIND "${source_text}" "${original_rule}" first_match)
if(first_match EQUAL -1)
    message(FATAL_ERROR "Expected ISAR lower-digit increment rule was absent")
endif()
string(LENGTH "${original_rule}" original_rule_length)
math(EXPR tail_offset "${first_match} + ${original_rule_length}")
string(SUBSTRING "${source_text}" ${tail_offset} -1 source_tail)
string(FIND "${source_tail}" "${original_rule}" second_match)
if(NOT second_match EQUAL -1)
    message(FATAL_ERROR "ISAR rule transform matched more than once")
endif()
string(REPLACE "${original_rule}" "${mutated_rule}" mutant_text "${source_text}")
if(mutant_text STREQUAL source_text)
    message(FATAL_ERROR "ISAR rule transform did not change the source")
endif()
get_filename_component(mutant_directory "${MUTANT_SOURCE}" DIRECTORY)
file(MAKE_DIRECTORY "${mutant_directory}")
file(WRITE "${MUTANT_SOURCE}" "${mutant_text}")

if(TRANSFORM_ONLY)
    return()
endif()

foreach(required ROOT_BINARY_DIR FIXTURE MUTANT_EXECUTABLE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

execute_process(
    COMMAND "${ROOT_BINARY_DIR}/diagnostic_devices" --isar-wrap "${FIXTURE}"
    RESULT_VARIABLE production_status
    OUTPUT_VARIABLE production_output
    ERROR_VARIABLE production_error
    TIMEOUT 30
)
if(NOT production_status EQUAL 0 OR
   NOT production_output MATCHES "ok 1 - ISAR upper digit is preserved while lower digit wraps")
    message(FATAL_ERROR
        "Production oracle failed before mutant check (${production_status}): ${production_output}${production_error}")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" --build "${ROOT_BINARY_DIR}" --target diagnostic_devices_mutant
    RESULT_VARIABLE build_status
    OUTPUT_VARIABLE build_output
    ERROR_VARIABLE build_error
    TIMEOUT 120
)
if(NOT build_status EQUAL 0)
    message(FATAL_ERROR "ISAR mutant failed to build: ${build_output}${build_error}")
endif()

execute_process(
    COMMAND "${MUTANT_EXECUTABLE}" --isar-wrap "${FIXTURE}"
    RESULT_VARIABLE mutant_status
    OUTPUT_VARIABLE mutant_output
    ERROR_VARIABLE mutant_error
    TIMEOUT 30
)
if(NOT mutant_status EQUAL 41 OR
   NOT mutant_output MATCHES "not ok 1 - ISAR upper digit is preserved while lower digit wraps" OR
   NOT mutant_error MATCHES "ASSERT_FAIL: ISAR wrap expected 0x27=c3 and ISAR=0x20")
    message(FATAL_ERROR
        "ISAR mutant did not fail at the intended wrap assertion (status ${mutant_status}): ${mutant_output}${mutant_error}")
endif()
message(STATUS "ISAR mutant rejected by the literal 0x27-to-0x20 wrap assertion")
