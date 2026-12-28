cmake_minimum_required(VERSION 3.20)
project(scheme C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

add_compile_options(-Wall -Wextra -Wpedantic)

option(SCHEME_SANITIZE "Build with ASan and UBSan" OFF)
if(SCHEME_SANITIZE)
    # Undefined behavior stops the program, so tests and fuzzers see it.
    add_compile_options(-fsanitize=address,undefined
        -fno-sanitize-recover=undefined -fno-omit-frame-pointer)
    # Fresh heap blocks after each collection reveal stale addresses.
    add_compile_definitions(SCHEME_GC_FRESH_SPACES)
    add_link_options(-fsanitize=address,undefined)
endif()

# Fuzz targets for libFuzzer, which needs Clang:
#   CC=clang cmake -DSCHEME_FUZZ=ON -DSCHEME_SANITIZE=ON <source dir>
#   ./fuzz_reader -dict=<source dir>/fuzz/scheme.dict <corpus dir>
# ci/fuzz.sh runs a target with the options it needs, for a given time.
option(SCHEME_FUZZ "Build the fuzz targets" OFF)
if(SCHEME_FUZZ)
    add_compile_options(-fsanitize=fuzzer-no-link)
endif()

set(SCHEME_BUILTINS
    src/builtins.c
    src/builtins_base.c
    src/builtins_control.c
    src/builtins_number.c
    src/builtins_port.c
    src/builtins_record.c
    src/builtins_system.c
    src/builtins_text.c
    src/builtins_vector.c
)
set_source_files_properties(${SCHEME_BUILTINS} PROPERTIES
    COMPILE_OPTIONS -Wno-unused-parameter)

add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/prelude.c
    COMMAND ${CMAKE_COMMAND}
        -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/src/prelude.scm
        -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/prelude.c
        -DNAME=scheme__prelude
        -DINCLUDE=builtins.h
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS src/prelude.scm cmake/embed.cmake
    COMMENT "Embedding the prelude"
)

add_library(scheme_core STATIC
    ${SCHEME_BUILTINS}
    ${CMAKE_CURRENT_BINARY_DIR}/prelude.c
    src/arith.c
    src/bigint_tommath.c
    src/budget.c
    src/bytevector.c
    src/chainbuf.c
    src/compiler.c
    src/environment.c
    src/error_object.c
    src/gc.c
    src/idmap.c
    src/lexer.c
    src/module.c
    src/number.c
    src/number_text.c
    src/port.c
    src/printer.c
    src/procedure.c
    src/reader.c
    src/record.c
    src/report.c
    src/scheme.c
    src/str.c
    src/symbol.c
    src/syntax.c
    src/unicode_unistring.c
    src/value.c
    src/vector.c
    src/vm.c
)
target_include_directories(scheme_core PUBLIC include src)
target_link_libraries(scheme_core PRIVATE m tommath unistring)

add_executable(scheme src/main.c src/lineedit_libedit.c)
target_link_libraries(scheme PRIVATE scheme_core edit ${CMAKE_DL_LIBS})

# A module for the tests, built apart from the interpreter as modules are.
# JSON as SRFI 180 describes it: a static library for hosts and the shared
# object srfi-180.so for the command line.
add_custom_command(
    OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/srfi-180-source.c
    COMMAND ${CMAKE_COMMAND}
        -DINPUT=${CMAKE_CURRENT_SOURCE_DIR}/lib/srfi-180/srfi-180.scm
        -DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/srfi-180-source.c
        -DNAME=srfi_180_source
        -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
    DEPENDS lib/srfi-180/srfi-180.scm cmake/embed.cmake
    COMMENT "Embedding the Scheme code of SRFI 180"
)
set(SRFI_180_SOURCES lib/srfi-180/srfi-180.c
    ${CMAKE_CURRENT_BINARY_DIR}/srfi-180-source.c)
add_library(scheme_srfi_180 STATIC ${SRFI_180_SOURCES})
target_include_directories(scheme_srfi_180 PUBLIC include lib/srfi-180)
add_library(srfi-180 MODULE ${SRFI_180_SOURCES})
target_include_directories(srfi-180 PRIVATE include lib/srfi-180)
target_compile_definitions(srfi-180 PRIVATE SCHEME_MODULE_SHARED)
set_target_properties(srfi-180 PROPERTIES PREFIX "")

add_library(scheme_sample MODULE tests/module_sample.c)
target_include_directories(scheme_sample PRIVATE include)
set_target_properties(scheme_sample PROPERTIES PREFIX "")

enable_testing()
add_executable(test_unicode tests/test_unicode.c)
target_link_libraries(test_unicode PRIVATE scheme_core)
add_test(NAME unicode COMMAND test_unicode)

add_executable(test_chainbuf tests/test_chainbuf.c)
target_link_libraries(test_chainbuf PRIVATE scheme_core)
add_test(NAME chainbuf COMMAND test_chainbuf)

add_executable(test_lexer tests/test_lexer.c)
target_link_libraries(test_lexer PRIVATE scheme_core)
add_test(NAME lexer COMMAND test_lexer)

add_executable(test_value tests/test_value.c)
target_link_libraries(test_value PRIVATE scheme_core)
add_test(NAME value COMMAND test_value)

add_executable(test_gc tests/test_gc.c)
target_link_libraries(test_gc PRIVATE scheme_core)
add_test(NAME gc COMMAND test_gc)

add_executable(test_str tests/test_str.c)
target_link_libraries(test_str PRIVATE scheme_core)
add_test(NAME str COMMAND test_str)

add_executable(test_symbol tests/test_symbol.c)
target_link_libraries(test_symbol PRIVATE scheme_core)
add_test(NAME symbol COMMAND test_symbol)

add_executable(test_vector tests/test_vector.c)
target_link_libraries(test_vector PRIVATE scheme_core)
add_test(NAME vector COMMAND test_vector)

add_executable(test_bytevector tests/test_bytevector.c)
target_link_libraries(test_bytevector PRIVATE scheme_core)
add_test(NAME bytevector COMMAND test_bytevector)

add_executable(test_bigint tests/test_bigint.c)
target_link_libraries(test_bigint PRIVATE scheme_core)
add_test(NAME bigint COMMAND test_bigint)

add_executable(test_number tests/test_number.c)
target_link_libraries(test_number PRIVATE scheme_core m)
add_test(NAME number COMMAND test_number)

add_executable(test_arith tests/test_arith.c)
target_link_libraries(test_arith PRIVATE scheme_core m)
add_test(NAME arith COMMAND test_arith)

add_executable(test_number_text tests/test_number_text.c)
target_link_libraries(test_number_text PRIVATE scheme_core m)
add_test(NAME number_text COMMAND test_number_text)

add_executable(test_idmap tests/test_idmap.c)
target_link_libraries(test_idmap PRIVATE scheme_core)
add_test(NAME idmap COMMAND test_idmap)

add_executable(test_port tests/test_port.c)
target_link_libraries(test_port PRIVATE scheme_core)
add_test(NAME port COMMAND test_port)

add_executable(test_reader tests/test_reader.c)
target_link_libraries(test_reader PRIVATE scheme_core)
add_test(NAME reader COMMAND test_reader)

add_executable(test_printer tests/test_printer.c)
target_link_libraries(test_printer PRIVATE scheme_core)
add_test(NAME printer COMMAND test_printer)

add_executable(test_vm tests/test_vm.c)
target_link_libraries(test_vm PRIVATE scheme_core)
add_test(NAME vm COMMAND test_vm)

# Programs run by the interpreter, from a directory other than theirs.
add_test(NAME program
    COMMAND scheme ${CMAKE_CURRENT_SOURCE_DIR}/tests/programs/main.scm you)
set_tests_properties(program PROPERTIES
    PASS_REGULAR_EXPRESSION "^\"hello you\"\ndone\n$")
add_test(NAME program_error
    COMMAND scheme ${CMAKE_CURRENT_SOURCE_DIR}/tests/programs/error.scm)
set_tests_properties(program_error PROPERTIES WILL_FAIL TRUE)
add_test(NAME program_module
    COMMAND scheme --module $<TARGET_FILE:scheme_sample>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/programs/module.scm)
set_tests_properties(program_module PROPERTIES
    PASS_REGULAR_EXPRESSION "^\\(2 4 6\\)\n$")

add_executable(test_module tests/test_module.c tests/module_sample.c)
target_link_libraries(test_module PRIVATE scheme_core)
add_test(NAME module COMMAND test_module)
add_executable(test_srfi_180 tests/test_srfi_180.c)
target_link_libraries(test_srfi_180 PRIVATE scheme_core scheme_srfi_180)
add_test(NAME srfi_180 COMMAND test_srfi_180)
add_test(NAME program_srfi_180
    COMMAND scheme --module $<TARGET_FILE:srfi-180>
        ${CMAKE_CURRENT_SOURCE_DIR}/tests/programs/srfi-180.scm)
set_tests_properties(program_srfi_180 PROPERTIES
    PASS_REGULAR_EXPRESSION "^\\[1,{\"a\":null}\\]\nok\n$")

if(SCHEME_FUZZ)
    foreach(target lexer reader number eval api json)
        add_executable(fuzz_${target} fuzz/fuzz_${target}.c)
        target_link_libraries(fuzz_${target} PRIVATE scheme_core)
        target_link_options(fuzz_${target} PRIVATE -fsanitize=fuzzer)
    endforeach()
    target_sources(fuzz_api PRIVATE tests/module_sample.c)
    target_link_libraries(fuzz_json PRIVATE scheme_srfi_180)
endif()

find_package(Threads REQUIRED)
add_executable(test_instance tests/test_instance.c)
target_link_libraries(test_instance PRIVATE scheme_core Threads::Threads)
add_test(NAME instance
    COMMAND test_instance ${CMAKE_CURRENT_SOURCE_DIR}/tests/programs)
