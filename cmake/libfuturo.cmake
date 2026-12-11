# SPDX-License-Identifier: Apache-2.0
# Build an isolated, verified copy of the pinned public libfuturo source.

set(IK_LIBFUTURO_REVISION "ee59aae281ff2d21a157c5aa2377197994fec559")
set(IK_LIBFUTURO_REPOSITORY "https://github.com/szTheory/libfuturo.git")
set(_ik_sdk_base "${CMAKE_BINARY_DIR}/libfuturo-source-base")
set(_ik_sdk_source "${CMAKE_BINARY_DIR}/libfuturo-source")
set(_ik_sdk_binary "${CMAKE_BINARY_DIR}/libfuturo-build")
set(_ik_sdk_patch "${CMAKE_CURRENT_LIST_DIR}/../src/host/libfuturo/impartialkid-profile.patch")

find_package(Git REQUIRED)

if(NOT EXISTS "${_ik_sdk_base}/.git")
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" init --quiet "${_ik_sdk_base}"
        RESULT_VARIABLE _ik_git_result
        ERROR_VARIABLE _ik_git_error
    )
    if(NOT _ik_git_result EQUAL 0)
        message(FATAL_ERROR "Could not initialize the pinned libfuturo source: ${_ik_git_error}")
    endif()
endif()

execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" rev-parse --verify HEAD
    RESULT_VARIABLE _ik_head_result OUTPUT_VARIABLE _ik_sdk_revision
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" remote get-url origin
    RESULT_VARIABLE _ik_git_result OUTPUT_VARIABLE _ik_sdk_origin
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _ik_git_error)
if(NOT _ik_head_result EQUAL 0 AND NOT _ik_git_result EQUAL 0)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" remote add origin "${IK_LIBFUTURO_REPOSITORY}"
        RESULT_VARIABLE _ik_git_result
        ERROR_VARIABLE _ik_git_error
    )
    if(NOT _ik_git_result EQUAL 0)
        message(FATAL_ERROR "Could not set the pinned libfuturo origin: ${_ik_git_error}")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" remote get-url origin
        RESULT_VARIABLE _ik_git_result OUTPUT_VARIABLE _ik_sdk_origin
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _ik_git_error)
endif()
if(NOT _ik_git_result EQUAL 0 OR NOT _ik_sdk_origin STREQUAL IK_LIBFUTURO_REPOSITORY)
    message(FATAL_ERROR "Pinned libfuturo origin mismatch: '${_ik_sdk_origin}' ${_ik_git_error}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" status --porcelain=v1 --untracked-files=all
    RESULT_VARIABLE _ik_git_result OUTPUT_VARIABLE _ik_sdk_status
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _ik_git_error)
if(NOT _ik_git_result EQUAL 0 OR NOT _ik_sdk_status STREQUAL "")
    message(FATAL_ERROR "Pinned libfuturo base is not clean: ${_ik_sdk_status} ${_ik_git_error}")
endif()

# An interrupted initial fetch may have left a clean unborn repository.
if(NOT _ik_head_result EQUAL 0)
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" fetch --depth 1 origin "${IK_LIBFUTURO_REVISION}"
        RESULT_VARIABLE _ik_git_result
        OUTPUT_VARIABLE _ik_git_output
        ERROR_VARIABLE _ik_git_error
    )
    if(NOT _ik_git_result EQUAL 0)
        message(FATAL_ERROR "Could not fetch pinned libfuturo ${IK_LIBFUTURO_REVISION}: ${_ik_git_output}${_ik_git_error}")
    endif()
    execute_process(
        COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" checkout --quiet --detach FETCH_HEAD
        RESULT_VARIABLE _ik_git_result
        ERROR_VARIABLE _ik_git_error
    )
    if(NOT _ik_git_result EQUAL 0)
        message(FATAL_ERROR "Could not check out pinned libfuturo: ${_ik_git_error}")
    endif()
    execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_base}" rev-parse --verify HEAD
        RESULT_VARIABLE _ik_head_result OUTPUT_VARIABLE _ik_sdk_revision
        OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _ik_git_error)
endif()
if(NOT _ik_head_result EQUAL 0 OR NOT _ik_sdk_revision STREQUAL IK_LIBFUTURO_REVISION)
    message(FATAL_ERROR "Pinned libfuturo revision mismatch: '${_ik_sdk_revision}' ${_ik_git_error}")
endif()

# Recreate the owned downstream copy on every configure. The verified base is
# never patched, so a changed profile patch always starts from the exact pin.
file(REMOVE_RECURSE "${_ik_sdk_source}")
execute_process(
    COMMAND "${GIT_EXECUTABLE}" clone --quiet --no-hardlinks --local "${_ik_sdk_base}" "${_ik_sdk_source}"
    RESULT_VARIABLE _ik_git_result
    OUTPUT_VARIABLE _ik_git_output
    ERROR_VARIABLE _ik_git_error
)
if(NOT _ik_git_result EQUAL 0)
    message(FATAL_ERROR "Could not create a private libfuturo source copy: ${_ik_git_output}${_ik_git_error}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_source}" remote set-url origin "${IK_LIBFUTURO_REPOSITORY}"
    RESULT_VARIABLE _ik_git_result ERROR_VARIABLE _ik_git_error)
if(NOT _ik_git_result EQUAL 0)
    message(FATAL_ERROR "Could not set private libfuturo source origin: ${_ik_git_error}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_source}" remote get-url origin
    RESULT_VARIABLE _ik_git_result OUTPUT_VARIABLE _ik_source_origin
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _ik_git_error)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_source}" rev-parse HEAD
    RESULT_VARIABLE _ik_git_revision_result OUTPUT_VARIABLE _ik_source_revision
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _ik_revision_error)
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_source}" status --porcelain=v1 --untracked-files=all
    RESULT_VARIABLE _ik_git_status_result OUTPUT_VARIABLE _ik_source_status
    OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_VARIABLE _ik_status_error)
if(NOT _ik_git_result EQUAL 0 OR NOT _ik_source_origin STREQUAL IK_LIBFUTURO_REPOSITORY OR
   NOT _ik_git_revision_result EQUAL 0 OR NOT _ik_source_revision STREQUAL IK_LIBFUTURO_REVISION OR
   NOT _ik_git_status_result EQUAL 0 OR NOT _ik_source_status STREQUAL "")
    message(FATAL_ERROR "Private libfuturo copy did not match the clean public pin: ${_ik_git_error}${_ik_revision_error}${_ik_status_error}")
endif()

# Stage only owned public source and headers into the private downstream copy.
configure_file("${CMAKE_SOURCE_DIR}/src/host/libfuturo/profile.c"
    "${_ik_sdk_source}/src/impartialkid_profile.c" COPYONLY)
configure_file("${CMAKE_SOURCE_DIR}/src/machine.c"
    "${_ik_sdk_source}/src/impartialkid_machine.c" COPYONLY)
file(MAKE_DIRECTORY "${_ik_sdk_source}/include/impartialkid")
configure_file("${CMAKE_SOURCE_DIR}/include/impartialkid/machine.h"
    "${_ik_sdk_source}/include/impartialkid/machine.h" COPYONLY)

execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_source}" apply --check "${_ik_sdk_patch}"
    RESULT_VARIABLE _ik_patch_check_result ERROR_VARIABLE _ik_patch_error)
if(NOT _ik_patch_check_result EQUAL 0)
    message(FATAL_ERROR "The owned libfuturo patch does not apply cleanly: ${_ik_patch_error}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_source}" apply "${_ik_sdk_patch}"
    RESULT_VARIABLE _ik_patch_apply_result ERROR_VARIABLE _ik_patch_error)
if(NOT _ik_patch_apply_result EQUAL 0)
    message(FATAL_ERROR "Could not apply the owned libfuturo patch: ${_ik_patch_error}")
endif()
execute_process(COMMAND "${GIT_EXECUTABLE}" -C "${_ik_sdk_source}" diff --check
    RESULT_VARIABLE _ik_diff_check_result ERROR_VARIABLE _ik_diff_error)
if(NOT _ik_diff_check_result EQUAL 0)
    message(FATAL_ERROR "The private libfuturo patch has whitespace errors: ${_ik_diff_error}")
endif()

# Keep the SDK's internal conformance graph out of the root project's tests;
# its disabled-profile controls use the separately installed package below.
set(_ik_root_testing "${BUILD_TESTING}")
set(BUILD_TESTING OFF)
set(LIBFUTURO_ENABLE_MUHTARI OFF CACHE BOOL "" FORCE)
set(LIBFUTURO_ENABLE_GABBABOY OFF CACHE BOOL "" FORCE)
set(LIBFUTURO_BUILD_WEB OFF CACHE BOOL "" FORCE)
add_subdirectory("${_ik_sdk_source}" "${_ik_sdk_binary}")
get_property(_ik_sdk_targets DIRECTORY "${_ik_sdk_source}"
    PROPERTY BUILDSYSTEM_TARGETS)
foreach(_ik_sdk_target IN LISTS _ik_sdk_targets)
    if(NOT _ik_sdk_target STREQUAL "libfuturo" AND
       NOT _ik_sdk_target STREQUAL "impartialkid_machine_object")
        set_target_properties("${_ik_sdk_target}" PROPERTIES EXCLUDE_FROM_ALL TRUE)
    endif()
endforeach()
set(BUILD_TESTING "${_ik_root_testing}")
