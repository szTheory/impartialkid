# SPDX-License-Identifier: Apache-2.0

function(sha256_file path output_name)
    execute_process(
        COMMAND "${CMAKE_COMMAND}" -E sha256sum "${path}"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE line
        ERROR_VARIABLE error
        OUTPUT_STRIP_TRAILING_WHITESPACE)
    if(NOT result EQUAL 0 OR NOT line MATCHES "^([0-9a-fA-F]+)[ \t]")
        message(FATAL_ERROR "Could not hash staged file '${path}': ${error}${line}")
    endif()
    set(${output_name} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

function(require_same_digest input_file staged_file label evidence_name)
    sha256_file("${input_file}" source_digest)
    sha256_file("${staged_file}" staged_digest)
    if(NOT source_digest STREQUAL staged_digest)
        message(FATAL_ERROR "${label} staged digest differs from the checked input")
    endif()
    set(${evidence_name} "${staged_digest}" PARENT_SCOPE)
endfunction()

if(NOT DEFINED SOURCE_IDENTITY OR SOURCE_IDENTITY STREQUAL "")
    set(SOURCE_IDENTITY "source-identity-unavailable")
endif()

foreach(install_dir IN ITEMS "${INSTALL_BINDIR}" "${INSTALL_LIBDIR}" "${INSTALL_DATADIR}")
    if(install_dir STREQUAL "" OR IS_ABSOLUTE "${install_dir}" OR install_dir MATCHES "(^|/)\\.\\.(/|$)")
        message(FATAL_ERROR "Diagnostic staging needs a prefix-relative install directory: '${install_dir}'")
    endif()
endforeach()

file(REMOVE_RECURSE "${PREFIX}")
file(MAKE_DIRECTORY "${PREFIX}")
execute_process(
    COMMAND "${CMAKE_COMMAND}" --install "${BUILD_DIR}"
        --prefix "${PREFIX}" --component diagnostic
    RESULT_VARIABLE install_result
    OUTPUT_VARIABLE install_output
    ERROR_VARIABLE install_error)
if(NOT install_result EQUAL 0)
    message(FATAL_ERROR "Diagnostic component installation failed: ${install_output}${install_error}")
endif()

set(runner_relative "${INSTALL_BINDIR}/${RUNNER_NAME}")
set(module_relative "${INSTALL_LIBDIR}/${MODULE_NAME}")
set(fixture_relative "${INSTALL_DATADIR}/impartialkid/diagnostic/channel-f.ikd")
set(project_license_relative "${INSTALL_DATADIR}/licenses/impartialkid/LICENSE")
set(libretro_notice_relative "${INSTALL_DATADIR}/licenses/impartialkid/libretro.h")
set(runner_path "${PREFIX}/${runner_relative}")
set(module_path "${PREFIX}/${module_relative}")
set(fixture_path "${PREFIX}/${fixture_relative}")
set(project_license_path "${PREFIX}/${project_license_relative}")
set(libretro_notice_path "${PREFIX}/${libretro_notice_relative}")
set(expected_files
    "${runner_relative}"
    "${module_relative}"
    "${fixture_relative}"
    "${project_license_relative}"
    "${libretro_notice_relative}")
file(GLOB_RECURSE actual_files LIST_DIRECTORIES false
    RELATIVE "${PREFIX}" "${PREFIX}/*")
list(SORT expected_files)
list(SORT actual_files)
if(NOT actual_files STREQUAL expected_files)
    message(FATAL_ERROR "Diagnostic stage inventory mismatch. Expected [${expected_files}], got [${actual_files}]")
endif()

require_same_digest("${BUILT_RUNNER_PATH}" "${runner_path}" runner runner_digest)
require_same_digest("${BUILT_MODULE_PATH}" "${module_path}" module module_digest)
require_same_digest("${BUILT_FIXTURE_PATH}" "${fixture_path}" fixture fixture_digest)
require_same_digest("${SOURCE_DIR}/LICENSE" "${project_license_path}"
    project_license project_license_digest)
require_same_digest("${SOURCE_DIR}/third_party/libretro/libretro.h"
    "${libretro_notice_path}" libretro_notice libretro_notice_digest)

execute_process(
    COMMAND "${runner_path}" --run "${fixture_path}" --cycles 100000
    RESULT_VARIABLE cli_result
    OUTPUT_VARIABLE cli_output
    ERROR_VARIABLE cli_error)
if(NOT cli_result EQUAL 0 OR NOT cli_output MATCHES "frame_completed=1" OR
   NOT cli_output MATCHES "video=128x64 rgb24 pitch=384 bytes=24576" OR
   NOT cli_output MATCHES "audio=48000Hz mono s16 samples=800")
    message(FATAL_ERROR "Staged CLI check failed: ${cli_output}${cli_error}")
endif()

execute_process(
    COMMAND "${HARNESS}" "${module_path}" "${fixture_path}"
    RESULT_VARIABLE abi_result
    OUTPUT_VARIABLE abi_output
    ERROR_VARIABLE abi_error)
if(NOT abi_result EQUAL 0)
    message(FATAL_ERROR "Staged module ABI check failed: ${abi_output}${abi_error}")
endif()

file(WRITE "${EVIDENCE_FILE}"
    "source_identity=${SOURCE_IDENTITY}\n"
    "host_system=${CMAKE_HOST_SYSTEM_NAME}\n"
    "cmake_version=${CMAKE_VERSION}\n"
    "compiler_path=${C_COMPILER}\n"
    "compiler_id=${C_COMPILER_ID}\n"
    "compiler_version=${C_COMPILER_VERSION}\n"
    "libfuturo_revision=${LIBFUTURO_REVISION}\n"
    "nesturbator_revision=${NESTURBATOR_REVISION}\n"
    "libretro_common_revision=${LIBRETRO_HEADER_REVISION}\n"
    "sha256.${runner_relative}=${runner_digest}\n"
    "sha256.${module_relative}=${module_digest}\n"
    "sha256.${fixture_relative}=${fixture_digest}\n"
    "sha256.${project_license_relative}=${project_license_digest}\n"
    "sha256.${libretro_notice_relative}=${libretro_notice_digest}\n"
    "cli=passed\nabi=passed\n")
message(STATUS "Staged diagnostic installed exact allowlist; staged CLI and dynamic ABI checks passed")
