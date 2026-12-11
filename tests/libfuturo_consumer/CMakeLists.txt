# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.25)
project(libfuturo_relocated_consumer LANGUAGES C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

if(NOT DEFINED EXPECTED_INSTALL_PREFIX OR EXPECTED_INSTALL_PREFIX STREQUAL "")
    message(FATAL_ERROR "EXPECTED_INSTALL_PREFIX is required")
endif()
file(REAL_PATH "${EXPECTED_INSTALL_PREFIX}" _expected_prefix)
set(CMAKE_FIND_USE_PACKAGE_REGISTRY OFF)
set(CMAKE_FIND_USE_SYSTEM_PACKAGE_REGISTRY OFF)
find_package(libfuturo CONFIG REQUIRED
    PATHS "${_expected_prefix}/lib/cmake/libfuturo" NO_DEFAULT_PATH)

if(NOT TARGET libfuturo::libfuturo OR NOT TARGET nesturbator::nesturbator)
    message(FATAL_ERROR "moved package did not provide its declared targets")
endif()

function(assert_under_prefix candidate description)
    if(NOT EXISTS "${candidate}")
        message(FATAL_ERROR "${description} does not exist: ${candidate}")
    endif()
    file(REAL_PATH "${candidate}" _real_candidate)
    string(FIND "${_real_candidate}" "${_expected_prefix}/" _prefix_index)
    if(NOT _prefix_index EQUAL 0)
        message(FATAL_ERROR "${description} escaped the moved package: ${_real_candidate}")
    endif()
endfunction()

function(assert_target_location target output)
    foreach(_property IMPORTED_LOCATION IMPORTED_LOCATION_NOCONFIG
            IMPORTED_LOCATION_DEBUG IMPORTED_LOCATION_RELEASE)
        get_target_property(_candidate "${target}" "${_property}")
        if(_candidate AND NOT _candidate MATCHES "-NOTFOUND$")
            assert_under_prefix("${_candidate}" "${target} archive")
            file(REAL_PATH "${_candidate}" _real_location)
            file(RELATIVE_PATH _relative_location "${_expected_prefix}" "${_real_location}")
            set("${output}" "${_relative_location}" PARENT_SCOPE)
            return()
        endif()
    endforeach()
    message(FATAL_ERROR "${target} has no imported archive location")
endfunction()

assert_under_prefix("${libfuturo_DIR}/libfuturoConfig.cmake" "libfuturo config")
assert_under_prefix("${nesturbator_DIR}/nesturbatorConfig.cmake" "Nesturbator config")
assert_target_location(libfuturo::libfuturo _libfuturo_archive)
assert_target_location(nesturbator::nesturbator _nesturbator_archive)
get_target_property(_libfuturo_includes libfuturo::libfuturo INTERFACE_INCLUDE_DIRECTORIES)
get_target_property(_nesturbator_includes nesturbator::nesturbator INTERFACE_INCLUDE_DIRECTORIES)
foreach(_target_include IN ITEMS _libfuturo_includes _nesturbator_includes)
    if(NOT ${_target_include})
        message(FATAL_ERROR "${_target_include} target has no public include directory")
    endif()
    foreach(_include IN LISTS ${_target_include})
        if(_include MATCHES "\\$<")
            message(FATAL_ERROR "unexpected generated include path: ${_include}")
        endif()
        assert_under_prefix("${_include}" "public include directory")
    endforeach()
endforeach()
assert_under_prefix("${_expected_prefix}/include/libfuturo/libfuturo.h"
    "public libfuturo header")
assert_under_prefix("${_expected_prefix}/include/nesturbator.h"
    "public Nesturbator header")
file(RELATIVE_PATH _libfuturo_config "${_expected_prefix}"
    "${libfuturo_DIR}/libfuturoConfig.cmake")
file(RELATIVE_PATH _nesturbator_config "${_expected_prefix}"
    "${nesturbator_DIR}/nesturbatorConfig.cmake")
file(RELATIVE_PATH _public_include "${_expected_prefix}" "${_expected_prefix}/include")
file(WRITE "${CMAKE_BINARY_DIR}/package-resolution.txt"
    "libfuturo-archive=${_libfuturo_archive}\n"
    "nesturbator-archive=${_nesturbator_archive}\n"
    "libfuturo-config=${_libfuturo_config}\n"
    "nesturbator-config=${_nesturbator_config}\n"
    "public-include=${_public_include}\n")

add_executable(libfuturo_consumer main.c)
target_link_libraries(libfuturo_consumer PRIVATE libfuturo::libfuturo)
if(CMAKE_C_COMPILER_ID MATCHES "Clang|GNU")
    target_compile_options(libfuturo_consumer PRIVATE -Wall -Wextra -Wpedantic -Werror)
elseif(MSVC)
    target_compile_options(libfuturo_consumer PRIVATE /W4 /WX)
endif()
