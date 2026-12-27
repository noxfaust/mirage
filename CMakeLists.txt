cmake_minimum_required(VERSION 3.25)
project(mirage VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

file(GLOB_RECURSE MIRAGE_SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(mirage ${MIRAGE_SOURCES})
add_library(mirage::mirage ALIAS mirage)
target_include_directories(mirage PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(mirage PRIVATE -Wall -Wextra -Wpedantic)

if(PROJECT_IS_TOP_LEVEL)
    # clangd looks in build/, so point it at whichever preset was configured last
    if(CMAKE_EXPORT_COMPILE_COMMANDS)
        file(
            CREATE_LINK ${CMAKE_BINARY_DIR}/compile_commands.json
            ${CMAKE_SOURCE_DIR}/build/compile_commands.json SYMBOLIC)
    endif()

    enable_testing()
    add_executable(mirage_tests tests/tests.cpp)
    target_link_libraries(mirage_tests PRIVATE mirage::mirage)
    target_compile_options(mirage_tests PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME mirage_tests COMMAND mirage_tests)
endif()
