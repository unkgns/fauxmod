# test/CMakeLists.txt - native unit, boundary, and real-bank smoke harnesses.

set(FAUX_TEST_SOURCES ${FAUX_SOURCES})
list(FILTER FAUX_TEST_SOURCES EXCLUDE REGEX "/wasi_preview1\\.cpp$")

function(fauxmod_configure_test_target name)
    set_target_properties(${name} PROPERTIES LINKER_LANGUAGE C)
    target_include_directories(${name} PRIVATE
        "${CMAKE_CURRENT_SOURCE_DIR}/../include"
        "${CMAKE_CURRENT_SOURCE_DIR}/../include/fauxmod"
        "${CMAKE_CURRENT_SOURCE_DIR}/../src"
        ${FAUXMOD_FMOD_INCLUDE_DIRS}
        "${WAMR_ROOT_DIR}/core/iwasm/include")
    target_compile_options(${name} PRIVATE
        -Wall -Wextra -Wno-unused-parameter
        $<$<COMPILE_LANGUAGE:CXX>:${FAUX_CXX_FLAGS}>)
    target_link_libraries(${name} PRIVATE wamr_host m dl pthread)
endfunction()

add_executable(fauxmod_smoke smoke.cpp ${FAUX_SOURCES})
fauxmod_configure_test_target(fauxmod_smoke)

set(FAUXMOD_TEST_MODULE "" CACHE FILEPATH
    "Guest module (.aot/.wasm) for guest-backed tests; empty reports them as skipped")
set(FAUXMOD_TEST_BANKS "" CACHE PATH
    "Directory of FMOD .bank files for fauxmod_smoke ctest (auto-uses test/fixtures/banks if present)")

set(_smoke_banks "${FAUXMOD_TEST_BANKS}")
if(NOT _smoke_banks AND EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/banks")
    file(GLOB _fixture_banks "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/banks/*.bank")
    if(_fixture_banks)
        set(_smoke_banks "${CMAKE_CURRENT_SOURCE_DIR}/fixtures/banks")
    endif()
endif()
if(FAUXMOD_TEST_MODULE AND _smoke_banks)
    add_test(NAME smoke
        COMMAND fauxmod_smoke "${FAUXMOD_TEST_MODULE}" "${_smoke_banks}")
    set_tests_properties(smoke PROPERTIES
        ENVIRONMENT "FAUXMOD_THREADED=1")
endif()

add_executable(fauxmod_wasi_read_test wasi_read_test.cpp ${FAUX_TEST_SOURCES})
fauxmod_configure_test_target(fauxmod_wasi_read_test)
add_test(NAME wasi_read COMMAND fauxmod_wasi_read_test)

add_executable(fauxmod_wire_boundary_test wire_boundary_test.cpp ${FAUX_SOURCES})
fauxmod_configure_test_target(fauxmod_wire_boundary_test)
add_test(NAME wire_boundary COMMAND fauxmod_wire_boundary_test)

add_executable(fauxmod_thread_model_test thread_model_test.cpp ${FAUX_SOURCES})
fauxmod_configure_test_target(fauxmod_thread_model_test)
if(FAUXMOD_TEST_MODULE)
    add_test(NAME thread_model
        COMMAND fauxmod_thread_model_test "${FAUXMOD_TEST_MODULE}")
else()
    add_test(NAME thread_model COMMAND fauxmod_thread_model_test)
endif()
set_tests_properties(thread_model PROPERTIES SKIP_RETURN_CODE 77)

add_executable(fauxmod_output_plugin_test output_plugin_test.cpp ${FAUX_SOURCES})
fauxmod_configure_test_target(fauxmod_output_plugin_test)
add_test(NAME output_plugin COMMAND fauxmod_output_plugin_test)
