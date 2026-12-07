
cmake_minimum_required(VERSION 3.20)
project(TomasuloStarter LANGUAGES C)

set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)

function(enable_warnings target)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4)
    else()
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wpedantic)
    endif()
endfunction()

add_library(tomasulo_core
    src/parser.c src/isa.c src/sim.c src/tomasulo.c
    src/memory.c src/cache.c src/branch.c src/pipeline.c)
target_include_directories(tomasulo_core PUBLIC include)
enable_warnings(tomasulo_core)

add_executable(tomasulo_cli src/main.c)
target_link_libraries(tomasulo_cli PRIVATE tomasulo_core)
enable_warnings(tomasulo_cli)

if(WIN32)
    add_executable(tomasulo_gui WIN32 src/gui_win32.c)
    target_link_libraries(tomasulo_gui PRIVATE tomasulo_core comdlg32 gdi32)
    enable_warnings(tomasulo_gui)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(cdb_tests tests/cdb_tests.c)
    target_include_directories(cdb_tests PRIVATE src)
    target_link_libraries(cdb_tests PRIVATE tomasulo_core)
    enable_warnings(cdb_tests)
    add_test(NAME cdb_broadcast COMMAND cdb_tests)

    add_executable(execution_tests tests/execution_tests.c)
    target_include_directories(execution_tests PRIVATE src)
    target_link_libraries(execution_tests PRIVATE tomasulo_core)
    enable_warnings(execution_tests)
    add_test(NAME execution_readiness COMMAND execution_tests)

    add_executable(memory_scheduler_tests tests/memory_scheduler_tests.c)
    target_link_libraries(memory_scheduler_tests PRIVATE tomasulo_core)
    enable_warnings(memory_scheduler_tests)
    add_test(NAME tomasulo_memory COMMAND memory_scheduler_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/memory_scheduler.asm")

    add_executable(starter_tests tests/starter_tests.c)
    target_link_libraries(starter_tests PRIVATE tomasulo_core)
    enable_warnings(starter_tests)
    add_test(NAME starter_core COMMAND starter_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/arithmetic.asm"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/project_loop.asm"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/invalid_assembly.asm"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/isa_coverage.asm")

    add_executable(branch_tests tests/branch_tests.c)
    target_link_libraries(branch_tests PRIVATE tomasulo_core)
    enable_warnings(branch_tests)
    add_test(NAME branch_unit COMMAND branch_tests)

    add_executable(branch_recovery_tests tests/branch_recovery_tests.c)
    target_link_libraries(branch_recovery_tests PRIVATE tomasulo_core)
    enable_warnings(branch_recovery_tests)
    add_test(NAME branch_recovery COMMAND branch_recovery_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/branch_loop.asm"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/branch_flush.asm")

    add_executable(pipeline_tests tests/pipeline_tests.c)
    target_link_libraries(pipeline_tests PRIVATE tomasulo_core)
    enable_warnings(pipeline_tests)
    add_test(NAME pipeline_core COMMAND pipeline_tests
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/arithmetic.asm"
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/inorder_raw.asm")

    add_test(NAME starter_cli COMMAND tomasulo_cli
        "${CMAKE_CURRENT_SOURCE_DIR}/examples/arithmetic.asm")
    set_tests_properties(starter_cli PROPERTIES PASS_REGULAR_EXPRESSION "R2 = 12")
endif()
