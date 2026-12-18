# SPDX-License-Identifier: Apache-2.0
# One-run input delay negative control: rewrite the real libretro core.c so the
# diagnostic A button is delayed by exactly one run. The delay state lives at
# file scope and is cleared by retro_reset, so each harness capture starts from
# a clean slate. The IKD1 guest samples input only in its first frame, so the
# delayed value never reaches the guest and the frame-index input-response
# assertion must fail.
if(TRANSFORM_ONLY)
    if(NOT DEFINED SOURCE_FILE OR NOT DEFINED MUTANT_SOURCE)
        message(FATAL_ERROR "SOURCE_FILE and MUTANT_SOURCE are required")
    endif()

    # Exact-once replacement: the search text must appear, and only once.
    function(ik_replace_once text search replacement out_var)
        string(FIND "${text}" "${search}" first_match)
        if(first_match EQUAL -1)
            message(FATAL_ERROR
                "Expected transform anchor was absent. Expected exactly: ${search}")
        endif()
        string(LENGTH "${search}" search_length)
        math(EXPR tail_offset "${first_match} + ${search_length}")
        string(SUBSTRING "${text}" ${tail_offset} -1 text_tail)
        string(FIND "${text_tail}" "${search}" second_match)
        if(NOT second_match EQUAL -1)
            message(FATAL_ERROR
                "Transform anchor matched more than once. Expected exactly: ${search}")
        endif()
        string(REPLACE "${search}" "${replacement}" mutated "${text}")
        if(mutated STREQUAL text)
            message(FATAL_ERROR "Transform did not change the source: ${search}")
        endif()
        set(${out_var} "${mutated}" PARENT_SCOPE)
    endfunction()

    file(READ "${SOURCE_FILE}" source_text)
    # File-scope delay state, visible to both retro_reset and retro_run.
    ik_replace_once("${source_text}" "static libretro_core core;" "static libretro_core core;\nstatic uint8_t latency_delayed_pressed;" source_text)
    # Clear the delay whenever the harness reloads or resets the core, so the
    # input and no-input captures each observe a fresh one-run delay.
    ik_replace_once("${source_text}" "RETRO_API void retro_reset(void)\n{\n" "RETRO_API void retro_reset(void)\n{\n    latency_delayed_pressed = 0u;\n" source_text)
    # Delay the diagnostic input application by one run.
    ik_replace_once("${source_text}" "if (ik_machine_set_input(core.machine, pressed) != IK_STATUS_OK) {" "{ uint8_t latency_next = pressed;\n    pressed = latency_delayed_pressed;\n    latency_delayed_pressed = latency_next;\n    }\n    if (ik_machine_set_input(core.machine, pressed) != IK_STATUS_OK) {" source_text)

    get_filename_component(mutant_directory "${MUTANT_SOURCE}" DIRECTORY)
    file(MAKE_DIRECTORY "${mutant_directory}")
    file(WRITE "${MUTANT_SOURCE}" "${source_text}")
    return()
endif()

foreach(required HARNESS PRODUCTION_MODULE MUTANT_MODULE FIXTURE TEST_DIRECTORY)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

execute_process(
    COMMAND "${HARNESS}" --latency-contract "${PRODUCTION_MODULE}"
        "${FIXTURE}" "${TEST_DIRECTORY}"
    RESULT_VARIABLE production_status
    OUTPUT_VARIABLE production_output
    ERROR_VARIABLE production_error
    TIMEOUT 120
)
if(NOT production_status EQUAL 0 OR
   NOT production_output MATCHES "ok 1 - deterministic latency contract")
    message(FATAL_ERROR
        "Production oracle failed before mutant check (${production_status}): ${production_output}${production_error}")
endif()

execute_process(
    COMMAND "${HARNESS}" --latency-contract "${MUTANT_MODULE}"
        "${FIXTURE}" "${TEST_DIRECTORY}"
    RESULT_VARIABLE mutant_status
    OUTPUT_VARIABLE mutant_output
    ERROR_VARIABLE mutant_error
    TIMEOUT 120
)
if(mutant_status EQUAL 0)
    message(FATAL_ERROR
        "One-run-delayed input mutant did not fail the gate (status ${mutant_status}): ${mutant_output}${mutant_error}")
endif()
if(NOT mutant_output MATCHES "not ok 1 - deterministic latency contract" OR
   NOT mutant_error MATCHES "ASSERT_FAIL:" OR
   NOT mutant_error MATCHES "libretro input response frame index did not match the native trace")
    message(FATAL_ERROR
        "One-run-delayed input mutant failed for the wrong reason (status ${mutant_status}): ${mutant_output}${mutant_error}")
endif()
message(STATUS "One-run-delayed input rejected by the frame-index input-response assertion")
