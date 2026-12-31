
cmake_minimum_required(VERSION 3.20)

project(ASTL
    VERSION 1.0.0
    DESCRIPTION "ASTL - Audio C_STANDARD LIBRARY"
    LANGUAGES CXX
)

include(GNUInstallDirs)

# ============================================================
# Library
# ============================================================

add_library(ASTL INTERFACE)

add_library(ASTL::ASTL ALIAS ASTL)

target_compile_features(ASTL
    INTERFACE
        cxx_std_23
)

target_include_directories(ASTL
    INTERFACE
        $<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>
)

# ============================================================
# Platform configuration
# ============================================================

if(WIN32)

    target_compile_definitions(ASTL
        INTERFACE
            NOMINMAX
            WIN32_LEAN_AND_MEAN
    )

elseif(UNIX)

    # POSIX virtual memory APIs are provided by libc.
    # No additional library is normally required.

    if(APPLE)
        target_compile_definitions(ASTL
            INTERFACE
                ASTL_MACOS=1
        )
    elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
        target_compile_definitions(ASTL
            INTERFACE
                ASTL_LINUX=1
        )
    endif()

endif()

# ============================================================
# Compiler warnings
# ============================================================

option(ASTL_WARNINGS
    "Enable strict compiler warnings"
    ON
)

if(ASTL_WARNINGS)

    if(MSVC)

        target_compile_options(ASTL
            INTERFACE
                /W4
                /permissive-
                /Zc:__cplusplus
        )

    else()

        target_compile_options(ASTL
            INTERFACE
                -Wall
                -Wextra
                -Wpedantic
                -Wconversion
                -Wsign-conversion
                -Wshadow
        )

    endif()

endif()

# ============================================================
# Tests
# ============================================================

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    set(ASTL_BUILD_TESTS_DEFAULT ON)
else()
    set(ASTL_BUILD_TESTS_DEFAULT OFF)
endif()

option(ASTL_BUILD_TESTS
    "Build ASTL unit tests"
    ${ASTL_BUILD_TESTS_DEFAULT}
)

if(ASTL_BUILD_TESTS)

    enable_testing()

    

    add_executable(ASTL_tests
        tests/test_main.cpp
        tests/test_allocators.cpp
        tests/test_containers.cpp
    )

    target_link_libraries(ASTL_tests
        PRIVATE
            ASTL::ASTL
    )

    target_include_directories(ASTL_tests
        PRIVATE
            ${CMAKE_CURRENT_SOURCE_DIR}/tests
    )

    # Build the tests under the spec's rules (no exceptions, no RTTI, warnings
    # are errors) and keep assert() active even in Release builds.
    if(MSVC)
        target_compile_options(ASTL_tests PRIVATE /EHs-c- /GR- /WX /UNDEBUG)
        target_compile_definitions(ASTL_tests PRIVATE _HAS_EXCEPTIONS=0)
    else()
        target_compile_options(ASTL_tests
            PRIVATE
                -fno-exceptions
                -fno-rtti
                -Werror
                -UNDEBUG
        )
    endif()

    option(ASTL_SANITIZE
        "Build the tests with AddressSanitizer and UBSan (Clang/GCC)"
        OFF
    )

    if(ASTL_SANITIZE AND NOT MSVC)
        set(ASTL_SANITIZE_FLAGS
            -fsanitize=address,undefined
            -fno-sanitize-recover=all
            -fno-omit-frame-pointer
        )
        target_compile_options(ASTL_tests PRIVATE ${ASTL_SANITIZE_FLAGS})
        target_link_options(ASTL_tests PRIVATE ${ASTL_SANITIZE_FLAGS})
    endif()

    add_test(
        NAME ASTL_tests
        COMMAND ASTL_tests
    )
endif()

# ============================================================
# Examples
# ============================================================

# option(ASTL_BUILD_EXAMPLES
#     "Build allocator examples"
#     ON
# )

# if(ASTL_BUILD_EXAMPLES)

#     add_executable(ASTL_example
#         examples/main.cpp
#     )

#     target_link_libraries(ASTL_example
#         PRIVATE
#             ASTL::ASTL
#     )

# endif()

# ============================================================
# Installation
# ============================================================

install(
    DIRECTORY ASTL/
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR}/ASTL
)

install(
    TARGETS ASTL
    EXPORT ASTLTargets
)

install(
    EXPORT ASTLTargets
    FILE ASTLTargets.cmake
    NAMESPACE ASTL::
    DESTINATION ${CMAKE_INSTALL_LIBDIR}/cmake/ASTL
)
