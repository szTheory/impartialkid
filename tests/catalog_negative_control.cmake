# SPDX-License-Identifier: Apache-2.0
# Empty-table negative control: rewrite the generated standard count macro to
# 0u in the build tree. The array stays intact because ISO C11 forbids a
# zero-length initializer and the project treats warnings as errors. The sweep
# loops do nothing, so the literal 35 count guard must fail for the named
# reason while the production sweep still passes.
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
    ik_replace_once("${source_text}"
        "#define IK_CF_STANDARD_CART_COUNT 35u"
        "#define IK_CF_STANDARD_CART_COUNT 0u"
        source_text)

    get_filename_component(mutant_directory "${MUTANT_SOURCE}" DIRECTORY)
    file(MAKE_DIRECTORY "${mutant_directory}")
    file(WRITE "${MUTANT_SOURCE}" "${source_text}")
    return()
endif()

foreach(required PRODUCTION_EXECUTABLE MUTANT_EXECUTABLE)
    if(NOT DEFINED ${required})
        message(FATAL_ERROR "${required} is required")
    endif()
endforeach()

execute_process(
    COMMAND "${PRODUCTION_EXECUTABLE}"
    RESULT_VARIABLE production_status
    OUTPUT_VARIABLE production_output
    ERROR_VARIABLE production_error
    TIMEOUT 60
)
if(NOT production_status EQUAL 0 OR
   NOT production_output MATCHES
       "ok 1 - all 35 standard identities are admitted by exact size and CRC")
    message(FATAL_ERROR
        "Production oracle failed before mutant check (${production_status}): ${production_output}${production_error}")
endif()

execute_process(
    COMMAND "${MUTANT_EXECUTABLE}"
    RESULT_VARIABLE mutant_status
    OUTPUT_VARIABLE mutant_output
    ERROR_VARIABLE mutant_error
    TIMEOUT 60
)
if(mutant_status EQUAL 0)
    message(FATAL_ERROR
        "Empty-table mutant did not fail the gate (status ${mutant_status}): ${mutant_output}${mutant_error}")
endif()
if(NOT mutant_output MATCHES
       "not ok 1 - all 35 standard identities are admitted by exact size and CRC" OR
   NOT mutant_error MATCHES
       "ASSERT_FAIL: standard cart count does not match the literal 35")
    message(FATAL_ERROR
        "Empty-table mutant failed for the wrong reason (status ${mutant_status}): ${mutant_output}${mutant_error}")
endif()
message(STATUS "Empty catalog table rejected by the literal count assertion")
