# CMakeLists.txt - fauxmod, a typed FMOD Core + Studio C/C++ ABI shim over
# vendor FMOD HTML5 WebAssembly modules, driven by embedded WAMR.
#
# Compile-time Host ABI selection (-DFAUXMOD_FMOD_SDK=...):
#   - Pass an FMOD 1.10 SDK archive -> builds 1.10 drop-in (.so.10 / .a)
#   - Pass an FMOD 2.x  SDK archive -> builds 2.x  drop-in (.so.13/.14/.15 / .a)
# Both Host builds can load ANY canonical-wire Guest module (110s, 202s, 203t,
# 204t) at runtime via FAUXMOD_MODULE or fauxmod_start().
#
# C++20 core and ABI sources compile with -fno-exceptions -fno-rtti
# -fno-threadsafe-statics -fvisibility=hidden and link through the C compiler
# driver (LINKER_LANGUAGE C).
#
# SPDX-License-Identifier: MIT
cmake_minimum_required(VERSION 3.16)
if((NINTENDO_SWITCH OR FAUXMOD_HORIZ OR CMAKE_TOOLCHAIN_FILE MATCHES "Switch")
   AND (NOT DEFINED ENV{DEVKITPRO} OR "$ENV{DEVKITPRO}" STREQUAL ""))
    message(FATAL_ERROR
        "DEVKITPRO environment variable is not set (required for Horizon cross-compilation).")
endif()
project(fauxmod LANGUAGES C CXX ASM)

set(FAUXMOD_LIB_NAME "fauxmod"
    CACHE STRING "Base name of the built library")

if(NOT CMAKE_BUILD_TYPE)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "" FORCE)
endif()

# ------------------------------------------------------------------ #
# options                                                            #
# ------------------------------------------------------------------ #
option(FAUXMOD_SDL
    "Compile the built-in FMOD_SDL (SDL3) output plugin" ON)
option(FAUXMOD_BUILD_TESTS "Build the native shim unit & smoke harnesses" OFF)
option(FAUXMOD_HORIZ
    "Build the static Horizon/NRO shim archive instead of the host shared object" OFF)
option(FAUXMOD_WAMR_THREADS
    "Enable wasi-threads + shared linear memory for the FMOD pthread guest" ON)
option(FAUXMOD_WAMR_SIMD
    "Enable WASM 128-bit SIMD in the embedded WAMR runtime" ON)

if(NINTENDO_SWITCH)
    set(FAUXMOD_HORIZ ON)
endif()
if(FAUXMOD_HORIZ)
    set(FAUXMOD_BUILD_TESTS OFF)
endif()

# ------------------------------------------------------------------ #
# vendor FMOD SDK archive extraction (headers only)                  #
# ------------------------------------------------------------------ #
set(FAUXMOD_FMOD_SDK "" CACHE FILEPATH
    "Path to vendor FMOD Studio API SDK archive (fmodstudioapi*.zip or .tar.gz)")
if(NOT FAUXMOD_FMOD_SDK OR NOT EXISTS "${FAUXMOD_FMOD_SDK}")
    message(FATAL_ERROR
        "FAUXMOD_FMOD_SDK is required and must point to an official FMOD SDK "
        "archive (e.g. fmodstudioapi20315html5.zip or fmodstudioapi11020html5.zip).\n"
        "Pass -DFAUXMOD_FMOD_SDK=/path/to/fmodstudioapi...(.zip|.tar.gz).")
endif()

set(FAUXMOD_SDK_EXTRACT_DIR "${CMAKE_BINARY_DIR}/fmod-sdk")
set(FAUXMOD_SDK_STAMP "${FAUXMOD_SDK_EXTRACT_DIR}/.extracted")
set(_need_extract ON)
if(EXISTS "${FAUXMOD_SDK_STAMP}")
    file(READ "${FAUXMOD_SDK_STAMP}" _extracted_from)
    string(STRIP "${_extracted_from}" _extracted_from)
    if(_extracted_from STREQUAL "${FAUXMOD_FMOD_SDK}")
        set(_need_extract OFF)
    endif()
endif()
if(_need_extract)
    message(STATUS "Extracting FMOD headers from ${FAUXMOD_FMOD_SDK}")
    file(REMOVE_RECURSE "${FAUXMOD_SDK_EXTRACT_DIR}")
    file(MAKE_DIRECTORY "${FAUXMOD_SDK_EXTRACT_DIR}")
    # Patterns cover both 1.10 (lowlevel) and 2.x (core) archive layouts, so
    # tar may exit non-zero on unmatched globs; header presence is checked below.
    execute_process(
        COMMAND ${CMAKE_COMMAND} -E tar xzf "${FAUXMOD_FMOD_SDK}" --
            "*/api/core/inc/*" "*/api/lowlevel/inc/*" "*/api/studio/inc/*"
            "api/core/inc/*" "api/lowlevel/inc/*" "api/studio/inc/*"
        WORKING_DIRECTORY "${FAUXMOD_SDK_EXTRACT_DIR}"
        ERROR_QUIET)
endif()

file(GLOB_RECURSE _fmod_core_h "${FAUXMOD_SDK_EXTRACT_DIR}/*/fmod.h")
file(GLOB_RECURSE _fmod_studio_h "${FAUXMOD_SDK_EXTRACT_DIR}/*/fmod_studio.h")
if(NOT _fmod_core_h OR NOT _fmod_studio_h)
    file(REMOVE "${FAUXMOD_SDK_STAMP}")
    message(FATAL_ERROR
        "Could not locate fmod.h and fmod_studio.h inside '${FAUXMOD_FMOD_SDK}'.")
endif()
if(_need_extract)
    file(WRITE "${FAUXMOD_SDK_STAMP}" "${FAUXMOD_FMOD_SDK}\n")
endif()
list(GET _fmod_core_h 0 _fmod_core_h_0)
list(GET _fmod_studio_h 0 _fmod_studio_h_0)
get_filename_component(FAUXMOD_FMOD_CORE_INC "${_fmod_core_h_0}" DIRECTORY)
get_filename_component(FAUXMOD_FMOD_STUDIO_INC "${_fmod_studio_h_0}" DIRECTORY)
set(FAUXMOD_FMOD_INCLUDE_DIRS
    "${FAUXMOD_FMOD_CORE_INC}"
    "${FAUXMOD_FMOD_STUDIO_INC}")

# Parse FMOD_VERSION from fmod_common.h to determine official Linux SONAME major
set(FAUXMOD_SONAME_MAJOR "10")
if(EXISTS "${FAUXMOD_FMOD_CORE_INC}/fmod_common.h")
    file(READ "${FAUXMOD_FMOD_CORE_INC}/fmod_common.h" _fmod_common_txt)
    if(_fmod_common_txt MATCHES "#define[ \t]+FMOD_VERSION[ \t]+0x000([0-9])([0-9][0-9])([0-9][0-9])")
        set(_ver_maj "${CMAKE_MATCH_1}")
        set(_ver_min "${CMAKE_MATCH_2}")
        math(EXPR _ver_min_num "${_ver_min}")
        if(_ver_maj EQUAL 1)
            set(FAUXMOD_SONAME_MAJOR "${_ver_min_num}")
        elseif(_ver_maj EQUAL 2)
            math(EXPR FAUXMOD_SONAME_MAJOR "11 + ${_ver_min_num}")
        endif()
        message(STATUS "Detected Host FMOD SDK ${CMAKE_MATCH_1}.${CMAKE_MATCH_2}.${CMAKE_MATCH_3} (SONAME .so.${FAUXMOD_SONAME_MAJOR})")
    endif()
endif()

# ------------------------------------------------------------------ #
# WAMR location                                                      #
# ------------------------------------------------------------------ #
set(FAUXMOD_WAMR_DIR "" CACHE PATH
    "WAMR source tree; empty uses the third_party/wamr submodule")
if(NOT FAUXMOD_WAMR_DIR)
    set(FAUXMOD_WAMR_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/wamr")
endif()
if(NOT EXISTS "${FAUXMOD_WAMR_DIR}/build-scripts/runtime_lib.cmake")
    message(FATAL_ERROR
        "WAMR not found at '${FAUXMOD_WAMR_DIR}'.\n"
        "Initialise the submodule or pass -DFAUXMOD_WAMR_DIR=/path/to/wamr.")
endif()
set(WAMR_ROOT_DIR "${FAUXMOD_WAMR_DIR}")

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# ------------------------------------------------------------------ #
# SDL3 output plugin discovery                                       #
# ------------------------------------------------------------------ #
set(FAUXMOD_SDL_OK OFF)
if(FAUXMOD_SDL AND NOT FAUXMOD_HORIZ)
    find_package(SDL3 QUIET CONFIG)
    if(SDL3_FOUND AND TARGET SDL3::SDL3)
        set(SDL3_LIBRARIES SDL3::SDL3)
        if(TARGET SDL3::Headers)
            get_target_property(SDL3_INCLUDE_DIRS SDL3::Headers INTERFACE_INCLUDE_DIRECTORIES)
        else()
            get_target_property(SDL3_INCLUDE_DIRS SDL3::SDL3 INTERFACE_INCLUDE_DIRECTORIES)
        endif()
        set(FAUXMOD_SDL_OK ON)
    else()
        find_package(PkgConfig QUIET)
        if(PkgConfig_FOUND)
            pkg_check_modules(SDL3 QUIET sdl3)
        endif()
        if(SDL3_FOUND)
            set(FAUXMOD_SDL_OK ON)
        endif()
    endif()
    if(NOT FAUXMOD_SDL_OK)
        message(WARNING
            "SDL3 development files not found; building without built-in FMOD_SDL.")
    endif()
endif()

# ------------------------------------------------------------------ #
# embedded WAMR runtime (host and horiz)                             #
# ------------------------------------------------------------------ #
if(FAUXMOD_HORIZ)
    set(WAMR_BUILD_PLATFORM horiz)
    set(WAMR_BUILD_TARGET AARCH64)
else()
    set(WAMR_BUILD_PLATFORM linux)
    if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|amd64|AMD64)$")
        set(WAMR_BUILD_TARGET X86_64)
    else()
        set(WAMR_BUILD_TARGET AARCH64)
    endif()
endif()
set(WAMR_BUILD_INTERP 1)
set(WAMR_BUILD_FAST_INTERP 1)
set(WAMR_BUILD_AOT 1)
set(WAMR_BUILD_JIT 0)
set(WAMR_BUILD_FAST_JIT 0)
set(WAMR_BUILD_LIBC_BUILTIN 0)
set(WAMR_BUILD_LIBC_WASI 0)
set(WAMR_BUILD_LIBC_EMCC 0)
set(WAMR_BUILD_LIB_PTHREAD 0)
if(FAUXMOD_WAMR_THREADS)
    set(WAMR_BUILD_LIB_WASI_THREADS 1)
    set(WAMR_BUILD_SHARED_MEMORY 1)
else()
    set(WAMR_BUILD_THREAD_MGR 0)
    set(WAMR_BUILD_SHARED_MEMORY 0)
endif()
if(FAUXMOD_WAMR_SIMD)
    set(WAMR_BUILD_SIMD 1)
else()
    set(WAMR_BUILD_SIMD 0)
endif()
set(WAMR_BUILD_REF_TYPES 1)
set(WAMR_BUILD_BULK_MEMORY 1)
set(WAMR_DISABLE_HW_BOUND_CHECK 1)
set(WAMR_DISABLE_STACK_HW_BOUND_CHECK 1)
set(WAMR_DISABLE_WAKEUP_BLOCKING_OP 1)
include("${WAMR_ROOT_DIR}/build-scripts/runtime_lib.cmake")

if(FAUXMOD_HORIZ)
    add_library(wamr_horiz STATIC ${WAMR_RUNTIME_LIB_SOURCE})
    target_include_directories(wamr_horiz PUBLIC
        "${WAMR_ROOT_DIR}/core/iwasm/include")
else()
    add_library(wamr_host STATIC ${WAMR_RUNTIME_LIB_SOURCE})
    target_include_directories(wamr_host PUBLIC
        "${WAMR_ROOT_DIR}/core/iwasm/include")
    target_link_libraries(wamr_host PUBLIC m dl pthread)
endif()

# ------------------------------------------------------------------ #
# shim object library (C++20 core + ABI)                             #
# ------------------------------------------------------------------ #
set(FAUX_SOURCES
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/runtime.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/audio_puller.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/wasi_preview1.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/core/fauxmod_SDL.c"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/abi/abi_core.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/abi/abi_studio.cpp"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/abi/abi_symbols.cpp")

set(FAUX_CXX_FLAGS
    -std=c++20
    -fno-exceptions
    -fno-rtti
    -fno-threadsafe-statics
    -fvisibility=hidden
    -fvisibility-inlines-hidden)

add_library(fauxmod_objects OBJECT ${FAUX_SOURCES})
target_include_directories(fauxmod_objects PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
    "${CMAKE_CURRENT_SOURCE_DIR}/include/fauxmod"
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${WAMR_ROOT_DIR}/core/iwasm/include"
    ${FAUXMOD_FMOD_INCLUDE_DIRS})
target_compile_options(fauxmod_objects PRIVATE
    -Wall -Wextra
    $<$<COMPILE_LANGUAGE:C>:-fvisibility=hidden>
    $<$<COMPILE_LANGUAGE:CXX>:${FAUX_CXX_FLAGS}>)

if(FAUXMOD_SDL_OK)
    target_include_directories(fauxmod_objects PRIVATE ${SDL3_INCLUDE_DIRS})
    target_compile_definitions(fauxmod_objects PRIVATE FAUXMOD_HAVE_SDL3=1)
endif()

# ------------------------------------------------------------------ #
# static Horizon archive                                             #
# ------------------------------------------------------------------ #
if(FAUXMOD_HORIZ)
    if(NOT DEFINED LIBNX OR "${LIBNX}" STREQUAL "")
        set(LIBNX "${NX_ROOT}")
    endif()
    if(NOT DEFINED LIBNX OR NOT EXISTS "${LIBNX}/include")
        message(FATAL_ERROR
            "LIBNX include directory not found (LIBNX='${LIBNX}').")
    endif()
    set(FAUXMOD_SDL3_INCLUDE_DIRS ""
        CACHE STRING "SDL3 include directories for horiz build")
    set(FAUXMOD_SDL3_PREFIX_HEADER ""
        CACHE FILEPATH "Optional prefix header for SDL3 symbol renaming on horiz")
    target_include_directories(wamr_horiz SYSTEM BEFORE PUBLIC "${LIBNX}/include")
    target_include_directories(fauxmod_objects SYSTEM BEFORE PUBLIC "${LIBNX}/include")
    if(FAUXMOD_SDL)
        if(NOT FAUXMOD_SDL3_INCLUDE_DIRS)
            find_package(PkgConfig QUIET)
            if(PkgConfig_FOUND)
                pkg_check_modules(SDL3 QUIET sdl3)
            endif()
            if(SDL3_FOUND AND SDL3_INCLUDE_DIRS)
                set(FAUXMOD_SDL3_INCLUDE_DIRS "${SDL3_INCLUDE_DIRS}")
            else()
                find_path(FAUXMOD_SDL3_AUTO_INC SDL3/SDL.h)
                if(FAUXMOD_SDL3_AUTO_INC)
                    set(FAUXMOD_SDL3_INCLUDE_DIRS "${FAUXMOD_SDL3_AUTO_INC}")
                endif()
            endif()
        endif()
        if(NOT FAUXMOD_SDL3_INCLUDE_DIRS)
            message(FATAL_ERROR
                "FAUXMOD_SDL=ON on Horizon requires SDL3 headers: pass -DFAUXMOD_SDL3_INCLUDE_DIRS=...")
        endif()
        foreach(_inc IN LISTS FAUXMOD_SDL3_INCLUDE_DIRS)
            if(NOT EXISTS "${_inc}")
                message(FATAL_ERROR
                    "FAUXMOD_SDL3_INCLUDE_DIRS entry does not exist: ${_inc}")
            endif()
        endforeach()
        target_include_directories(fauxmod_objects PUBLIC ${FAUXMOD_SDL3_INCLUDE_DIRS})
        target_compile_definitions(fauxmod_objects PUBLIC FAUXMOD_HAVE_SDL3=1)
        if(FAUXMOD_SDL3_PREFIX_HEADER)
            if(NOT EXISTS "${FAUXMOD_SDL3_PREFIX_HEADER}")
                message(FATAL_ERROR
                    "FAUXMOD_SDL3_PREFIX_HEADER does not exist: ${FAUXMOD_SDL3_PREFIX_HEADER}")
            endif()
            set_source_files_properties(
                "${CMAKE_CURRENT_SOURCE_DIR}/src/core/fauxmod_SDL.c"
                PROPERTIES COMPILE_OPTIONS "-include;${FAUXMOD_SDL3_PREFIX_HEADER}")
        endif()
    endif()
    target_compile_definitions(fauxmod_objects PUBLIC FAUXMOD_HORIZ=1)

    add_library(${FAUXMOD_LIB_NAME} STATIC $<TARGET_OBJECTS:fauxmod_objects>)
    target_link_libraries(${FAUXMOD_LIB_NAME} PUBLIC wamr_horiz)
    return()
endif()

# ------------------------------------------------------------------ #
# host shared object (drop-in .so) and static archive (drop-in .a)   #
# ------------------------------------------------------------------ #
add_library(${FAUXMOD_LIB_NAME} SHARED $<TARGET_OBJECTS:fauxmod_objects>)
set_target_properties(${FAUXMOD_LIB_NAME} PROPERTIES
    LINKER_LANGUAGE C
    LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/abi/fauxmod.map")
target_link_libraries(${FAUXMOD_LIB_NAME} PRIVATE wamr_host m dl pthread)
target_link_options(${FAUXMOD_LIB_NAME} PRIVATE
    -Wl,-Bsymbolic-functions
    "-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/abi/fauxmod.map")
if(FAUXMOD_SDL_OK)
    target_link_libraries(${FAUXMOD_LIB_NAME} PRIVATE ${SDL3_LIBRARIES})
endif()

add_library(${FAUXMOD_LIB_NAME}_archive STATIC $<TARGET_OBJECTS:fauxmod_objects>)
set_target_properties(${FAUXMOD_LIB_NAME}_archive PROPERTIES
    OUTPUT_NAME "${FAUXMOD_LIB_NAME}")
target_link_libraries(${FAUXMOD_LIB_NAME}_archive PUBLIC wamr_host m dl pthread)
if(FAUXMOD_SDL_OK)
    target_link_libraries(${FAUXMOD_LIB_NAME}_archive PUBLIC ${SDL3_LIBRARIES})
endif()

set(FAUXMOD_ALIASES fmod fmodL fmodstudio fmodstudioL fmod_SDL)
foreach(alias ${FAUXMOD_ALIASES})
    add_custom_command(TARGET ${FAUXMOD_LIB_NAME} POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E create_symlink
                "$<TARGET_FILE_NAME:${FAUXMOD_LIB_NAME}>"
                "$<TARGET_FILE_DIR:${FAUXMOD_LIB_NAME}>/lib${alias}.so"
        COMMAND ${CMAKE_COMMAND} -E create_symlink
                "$<TARGET_FILE_NAME:${FAUXMOD_LIB_NAME}>"
                "$<TARGET_FILE_DIR:${FAUXMOD_LIB_NAME}>/lib${alias}.so.${FAUXMOD_SONAME_MAJOR}"
        VERBATIM)
    add_custom_command(TARGET ${FAUXMOD_LIB_NAME}_archive POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E create_symlink
                "$<TARGET_FILE_NAME:${FAUXMOD_LIB_NAME}_archive>"
                "$<TARGET_FILE_DIR:${FAUXMOD_LIB_NAME}_archive>/lib${alias}.a"
        VERBATIM)
endforeach()

include(GNUInstallDirs)
install(TARGETS ${FAUXMOD_LIB_NAME} ${FAUXMOD_LIB_NAME}_archive wamr_host
    ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR}
    LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR})
foreach(alias ${FAUXMOD_ALIASES})
    install(FILES
        "$<TARGET_FILE_DIR:${FAUXMOD_LIB_NAME}>/lib${alias}.so"
        "$<TARGET_FILE_DIR:${FAUXMOD_LIB_NAME}>/lib${alias}.so.${FAUXMOD_SONAME_MAJOR}"
        "$<TARGET_FILE_DIR:${FAUXMOD_LIB_NAME}_archive>/lib${alias}.a"
        DESTINATION ${CMAKE_INSTALL_LIBDIR})
endforeach()
install(DIRECTORY include/fauxmod DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
install(FILES
    include/fauxmod_wire.h
    include/fauxmod_wire_sig.hpp
    include/fauxmod_wire_ops.def
    DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})

# ------------------------------------------------------------------ #
# tests                                                              #
# ------------------------------------------------------------------ #
if(FAUXMOD_BUILD_TESTS)
    enable_testing()
    add_subdirectory(test)
endif()
