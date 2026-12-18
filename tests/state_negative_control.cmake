# SPDX-License-Identifier: Apache-2.0
# Omitted-field negative control: replace the tone-envelope write expression
# with a constant zero so the field is silently dropped from every save.
if(TRANSFORM_ONLY)
    if(NOT DEFINED SOURCE_FILE OR NOT DEFINED MUTANT_SOURCE)
        message(FATAL_ERROR "SOURCE_FILE and MUTANT_SOURCE are required")
    endif()

    set(original_rule "XS(uint64_t, tone_envelope_remaining, 8u, value <= IK_CHANNEL_F_TONE_DECAY_PHI, machine->tone_envelope_remaining)")
    set(mutated_rule "XS(uint64_t, tone_envelope_remaining, 8u, value <= IK_CHANNEL_F_TONE_DECAY_PHI, 0u)")
    file(READ "${SOURCE_FILE}" source_text)
    string(FIND "${source_text}" "${original_rule}" first_match)
    if(first_match EQUAL -1)
        message(FATAL_ERROR
            "Expected tone-envelope field-list entry was absent. Expected exactly: ${original_rule}")
    endif()
    string(LENGTH "${original_rule}" original_rule_length)
    math(EXPR tail_offset "${first_match} + ${original_rule_length}")
    string(SUBSTRING "${source_text}" ${tail_offset} -1 source_tail)
    string(FIND "${source_tail}" "${original_rule}" second_match)
    if(NOT second_match EQUAL -1)
        message(FATAL_ERROR
            "Tone-envelope field-list entry matched more than once. Expected exactly: ${original_rule}")
    endif()
    string(REPLACE "${original_rule}" "${mutated_rule}" mutant_text "${source_text}")
    if(mutant_text STREQUAL source_text)
        message(FATAL_ERROR "Tone-envelope transform did not change the source")
    endif()
    get_filename_component(mutant_directory "${MUTANT_SOURCE}" DIRECTORY)
    file(MAKE_DIRECTORY "${mutant_directory}")
    file(WRITE "${MUTANT_SOURCE}" "${mutant_text}")
    return()
endif()

foreach(required PRODUCTION_EXECUTABLE MUTANT_EXECUTABLE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

execute_process(
    COMMAND "${PRODUCTION_EXECUTABLE}" --negative-control
    RESULT_VARIABLE production_status
    OUTPUT_VARIABLE production_output
    ERROR_VARIABLE production_error
    TIMEOUT 60
)
if(NOT production_status EQUAL 0 OR
   NOT production_output MATCHES "ok 1 - state mid-run equality survives save and load")
    message(FATAL_ERROR
        "Production oracle failed before mutant check (${production_status}): ${production_output}${production_error}")
endif()

execute_process(
    COMMAND "${MUTANT_EXECUTABLE}" --negative-control
    RESULT_VARIABLE mutant_status
    OUTPUT_VARIABLE mutant_output
    ERROR_VARIABLE mutant_error
    TIMEOUT 60
)
if(NOT mutant_status EQUAL 43 OR
   NOT mutant_output MATCHES "not ok 1 - state mid-run equality survives save and load" OR
   NOT mutant_error MATCHES "ASSERT_FAIL:")
    message(FATAL_ERROR
        "Omitted-field mutant did not fail the mid-run equality check (status ${mutant_status}): ${mutant_output}${mutant_error}")
endif()
message(STATUS "Omitted tone-envelope field rejected by the mid-run equality assertion")
