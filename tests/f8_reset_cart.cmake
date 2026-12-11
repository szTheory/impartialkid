# SPDX-License-Identifier: Apache-2.0
if(NOT DEFINED RUNNER OR NOT DEFINED FIXTURE OR NOT DEFINED TEST_TMP)
    message(FATAL_ERROR "RUNNER, FIXTURE, and TEST_TMP are required")
endif()

execute_process(
    COMMAND "${RUNNER}" --run "${FIXTURE}" --cycles 56
    RESULT_VARIABLE run_status
    OUTPUT_VARIABLE run_output
    ERROR_VARIABLE run_error
)
if(NOT run_status EQUAL 0)
    message(FATAL_ERROR "Diagnostic run failed (${run_status}): ${run_error}\n${run_output}")
endif()
foreach(expected
        "guest_cycles=56"
        "stop=budget"
        "first_fetch=0x0000"
        "first_cart_fetch=0x0800"
        "last_fetch=0x0806"
        "last_opcode=0x4c"
        "pc0=0x0807"
        "pc1=0x0003"
        "isar=0x25"
        "scratchpad_25=0xa5"
        "accumulator=0xa5")
    string(FIND "${run_output}" "${expected}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Missing literal witness '${expected}' in runner output:\n${run_output}")
    endif()
endforeach()

execute_process(
    COMMAND "${RUNNER}" --run "${FIXTURE}" --cycles 0
    RESULT_VARIABLE idle_status
    OUTPUT_VARIABLE idle_output
    ERROR_VARIABLE idle_error
)
if(NOT idle_status EQUAL 0)
    message(FATAL_ERROR "Zero-budget run failed: ${idle_error}")
endif()
foreach(field first_fetch first_cart_fetch last_fetch last_opcode)
    if(NOT idle_output MATCHES "${field}=none")
        message(FATAL_ERROR "Zero-budget run reported a fetch: ${idle_output}")
    endif()
endforeach()

execute_process(
    COMMAND "${RUNNER}" --run "${TEST_TMP}/does-not-exist.ikd" --cycles 56
    RESULT_VARIABLE missing_status
    OUTPUT_VARIABLE missing_output
    ERROR_VARIABLE missing_error
)
if(missing_status EQUAL 0 OR NOT "${missing_output}${missing_error}" MATCHES "error=io")
    message(FATAL_ERROR "Missing image was not refused actionably: ${missing_output}${missing_error}")
endif()

file(MAKE_DIRECTORY "${TEST_TMP}")
file(WRITE "${TEST_TMP}/short.ikd" "IKD1")
execute_process(
    COMMAND "${RUNNER}" --run "${TEST_TMP}/short.ikd" --cycles 56
    RESULT_VARIABLE short_status
    OUTPUT_VARIABLE short_output
    ERROR_VARIABLE short_error
)
if(short_status EQUAL 0 OR NOT "${short_output}${short_error}" MATCHES "error=invalid_image")
    message(FATAL_ERROR "Short image was not refused actionably: ${short_output}${short_error}")
endif()
