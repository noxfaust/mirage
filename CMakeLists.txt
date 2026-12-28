cmake_minimum_required(VERSION 3.25)
project(mirage VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

include(cmake/CPM.cmake)
CPMAddPackage("gh:marzer/tomlplusplus@3.5.2")

file(GLOB_RECURSE MIRAGE_SOURCES CONFIGURE_DEPENDS src/*.cpp)
add_library(mirage ${MIRAGE_SOURCES})
add_library(mirage::mirage ALIAS mirage)
target_include_directories(mirage PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/include)
target_compile_options(mirage PRIVATE -Wall -Wextra -Wpedantic)
target_link_libraries(mirage PRIVATE tomlplusplus::tomlplusplus)
# errors are values here too: toml++ returns parse results instead of throwing
target_compile_definitions(mirage PRIVATE TOML_EXCEPTIONS=0)

if(PROJECT_IS_TOP_LEVEL)
    # clangd looks in build/, so point it at whichever preset was configured last
    if(CMAKE_EXPORT_COMPILE_COMMANDS)
        file(
            CREATE_LINK ${CMAKE_BINARY_DIR}/compile_commands.json
            ${CMAKE_SOURCE_DIR}/build/compile_commands.json SYMBOLIC)
    endif()

    CPMAddPackage("gh:noxfaust/ouch@0.1.1")
    add_executable(mirage_server server/main.cpp server/fix_listener.cpp)
    set_target_properties(mirage_server PROPERTIES OUTPUT_NAME mirage)
    target_link_libraries(mirage_server PRIVATE mirage::mirage ouch::ouch)
    target_compile_options(mirage_server PRIVATE -Wall -Wextra -Wpedantic)

    enable_testing()
    add_executable(mirage_tests tests/tests.cpp)
    target_link_libraries(mirage_tests PRIVATE mirage::mirage)
    target_compile_options(mirage_tests PRIVATE -Wall -Wextra -Wpedantic)
    target_compile_definitions(mirage_tests PRIVATE MIRAGE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
    add_test(NAME mirage_tests COMMAND mirage_tests)

    # the strategies' FIX engine, to prove the server speaks FIX the way real clients expect
    option(MIRAGE_QUICKFIX_TESTS "Test the FIX server with a real QuickFIX client" ON)
    if(MIRAGE_QUICKFIX_TESTS)
        CPMAddPackage(
            NAME quickfix
            GITHUB_REPOSITORY quickfix/quickfix
            GIT_TAG v1.16.0
            OPTIONS "QUICKFIX_SHARED_LIBS OFF" "QUICKFIX_EXAMPLES OFF" "QUICKFIX_TESTS OFF"
                    "HAVE_SSL OFF" "HAVE_PYTHON3 OFF"
                    # its default is lib/ in our source tree
                    "QUICKFIX_LIB_OUTPUT_DIR ${CMAKE_BINARY_DIR}/lib")
        # QuickFIX has undefined behaviour of its own; the sanitizers are for our code
        target_compile_options(quickfix PRIVATE -fno-sanitize=all)
        add_executable(mirage_quickfix_tests tests/quickfix_test.cpp)
        target_link_libraries(mirage_quickfix_tests PRIVATE quickfix)
        target_compile_options(mirage_quickfix_tests PRIVATE -Wall -Wextra -Wpedantic)
        target_compile_definitions(
            mirage_quickfix_tests PRIVATE MIRAGE_SERVER_PATH="$<TARGET_FILE:mirage_server>"
                                          QUICKFIX_SPEC_DIR="${quickfix_SOURCE_DIR}/spec")
        add_dependencies(mirage_quickfix_tests mirage_server)
        add_test(NAME mirage_quickfix_tests COMMAND mirage_quickfix_tests)
    endif()
endif()
