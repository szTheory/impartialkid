# SPDX-License-Identifier: Apache-2.0
foreach(_required IN ITEMS CMAKE_COMMAND SDK_BINARY_DIR SDK_SOURCE_DIR
        CONSUMER_SOURCE_DIR PROJECT_FIXTURE SOURCE_RESULT RELOCATION_TEST_DIR
        RELOCATION_EVIDENCE PLAN_BUILD_DIR)
    if(NOT DEFINED ${_required} OR "${${_required}}" STREQUAL "")
        message(FATAL_ERROR "${_required} is required")
    endif()
endforeach()

if(NOT EXISTS "${SOURCE_RESULT}")
    message(FATAL_ERROR "source consumer result is missing: ${SOURCE_RESULT}")
endif()
file(REMOVE_RECURSE "${RELOCATION_TEST_DIR}")
file(MAKE_DIRECTORY "${RELOCATION_TEST_DIR}/project")
set(_stage "${RELOCATION_TEST_DIR}/sdk-stage")
set(_moved "${RELOCATION_TEST_DIR}/sdk-moved")
set(_offline "${RELOCATION_TEST_DIR}/sdk-offline")
set(_consumer_build "${RELOCATION_TEST_DIR}/consumer-build")
set(_source_copy "${RELOCATION_TEST_DIR}/project")
set(_consumer_result "${RELOCATION_TEST_DIR}/relocated.result")

execute_process(COMMAND "${CMAKE_COMMAND}" --install "${SDK_BINARY_DIR}"
    --prefix "${_stage}" RESULT_VARIABLE _install_result
    OUTPUT_VARIABLE _install_output ERROR_VARIABLE _install_error)
if(NOT _install_result EQUAL 0)
    message(FATAL_ERROR "SDK install failed: ${_install_output}${_install_error}")
endif()
file(RENAME "${_stage}" "${_moved}")

foreach(_file IN ITEMS CMakeLists.txt main.c)
    configure_file("${CONSUMER_SOURCE_DIR}/${_file}"
        "${_source_copy}/${_file}" COPYONLY)
endforeach()
configure_file("${PROJECT_FIXTURE}" "${_source_copy}/channel-f.ikd" COPYONLY)

# Prove that no source, build, registry, or environment package path rescues
# the consumer when the moved installation is absent.
file(RENAME "${_moved}" "${_offline}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
        --unset=CMAKE_PREFIX_PATH --unset=libfuturo_DIR --unset=nesturbator_DIR
        --unset=CMAKE_MODULE_PATH --unset=PKG_CONFIG_PATH
        "${CMAKE_COMMAND}" -S "${_source_copy}"
        -B "${RELOCATION_TEST_DIR}/consumer-absent"
        "-DEXPECTED_INSTALL_PREFIX=${_moved}"
        -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
        -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
        -DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF
        -DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF
    RESULT_VARIABLE _absent_result OUTPUT_VARIABLE _absent_output
    ERROR_VARIABLE _absent_error)
file(RENAME "${_offline}" "${_moved}")
if(_absent_result EQUAL 0)
    message(FATAL_ERROR "isolated package configure unexpectedly succeeded without the moved prefix")
endif()

execute_process(
    COMMAND "${CMAKE_COMMAND}" -E env
        --unset=CMAKE_PREFIX_PATH --unset=libfuturo_DIR --unset=nesturbator_DIR
        --unset=CMAKE_MODULE_PATH --unset=PKG_CONFIG_PATH
        "${CMAKE_COMMAND}" -S "${_source_copy}" -B "${_consumer_build}"
        "-DEXPECTED_INSTALL_PREFIX=${_moved}"
        -DCMAKE_FIND_USE_PACKAGE_REGISTRY=OFF
        -DCMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY=OFF
        -DCMAKE_FIND_USE_CMAKE_ENVIRONMENT_PATH=OFF
        -DCMAKE_FIND_USE_PACKAGE_ROOT_PATH=OFF
    RESULT_VARIABLE _configure_result OUTPUT_VARIABLE _configure_output
    ERROR_VARIABLE _configure_error)
if(NOT _configure_result EQUAL 0)
    message(FATAL_ERROR "isolated moved-prefix configure failed: ${_configure_output}${_configure_error}")
endif()
execute_process(COMMAND "${CMAKE_COMMAND}" --build "${_consumer_build}"
    --target libfuturo_consumer RESULT_VARIABLE _build_result
    OUTPUT_VARIABLE _build_output ERROR_VARIABLE _build_error)
if(NOT _build_result EQUAL 0)
    message(FATAL_ERROR "relocated consumer build failed: ${_build_output}${_build_error}")
endif()
execute_process(COMMAND "${_consumer_build}/libfuturo_consumer"
        "${_source_copy}/channel-f.ikd" "${_consumer_result}"
    RESULT_VARIABLE _run_result OUTPUT_VARIABLE _run_output
    ERROR_VARIABLE _run_error)
if(NOT _run_result EQUAL 0)
    message(FATAL_ERROR "relocated consumer run failed: ${_run_output}${_run_error}")
endif()
file(READ "${SOURCE_RESULT}" _source_record)
file(READ "${_consumer_result}" _relocated_record)
if(NOT _source_record STREQUAL _relocated_record)
    message(FATAL_ERROR "source and relocated consumer result records differ")
endif()

set(_package_resolution "${_consumer_build}/package-resolution.txt")
if(NOT EXISTS "${_package_resolution}")
    message(FATAL_ERROR "relocated consumer did not record package resolution")
endif()
file(READ "${_package_resolution}" _resolution_text)
if(_resolution_text MATCHES "${SDK_SOURCE_DIR}|${SDK_BINARY_DIR}|sdk-stage")
    message(FATAL_ERROR "relocated resolution retained a source/build/staging path")
endif()
file(WRITE "${RELOCATION_EVIDENCE}" "${_resolution_text}missing-prefix=configure-failed-as-expected\nresult-record=identical\n")

find_program(_sha_tool NAMES shasum sha256sum REQUIRED)
set(_artifacts
    lib/liblibfuturo.a
    lib/libnesturbator.a
    lib/cmake/libfuturo/libfuturoConfig.cmake
    lib/cmake/nesturbator/nesturbatorConfig.cmake
    include/libfuturo/libfuturo.h)
set(_hash_evidence "sha256-tool=${_sha_tool}\n")
foreach(_relative IN LISTS _artifacts)
    execute_process(COMMAND "${_sha_tool}" -a 256 "${_moved}/${_relative}"
        RESULT_VARIABLE _hash_result OUTPUT_VARIABLE _hash_output
        ERROR_VARIABLE _hash_error)
    if(NOT _hash_result EQUAL 0)
        execute_process(COMMAND "${_sha_tool}" "${_moved}/${_relative}"
            RESULT_VARIABLE _hash_result OUTPUT_VARIABLE _hash_output
            ERROR_VARIABLE _hash_error)
    endif()
    if(NOT _hash_result EQUAL 0)
        message(FATAL_ERROR "SHA-256 failed for ${_relative}: ${_hash_error}")
    endif()
    string(REGEX MATCH "^[0-9a-fA-F]+" _hash "${_hash_output}")
    string(LENGTH "${_hash}" _hash_length)
    if(NOT _hash_length EQUAL 64)
        message(FATAL_ERROR "could not parse standard SHA-256 output for ${_relative}: ${_hash_output}")
    endif()
    string(APPEND _hash_evidence "${_relative}=${_hash}\n")
endforeach()
file(APPEND "${RELOCATION_EVIDENCE}" "${_hash_evidence}")

set(_preserved_install "${PLAN_BUILD_DIR}/libfuturo-qualified-install")
file(REMOVE_RECURSE "${_preserved_install}")
file(RENAME "${_moved}" "${_preserved_install}")
message(STATUS "relocated consumer passed: ${_run_output}")
file(REMOVE_RECURSE "${RELOCATION_TEST_DIR}")
