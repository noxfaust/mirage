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
    foreach(
        name IN ITEMS engine rules feed exchange venue fix_message fix_session fix_gateway)
        add_executable(${name}_test tests/${name}_test.cpp)
        target_link_libraries(${name}_test PRIVATE mirage::mirage)
        target_compile_options(${name}_test PRIVATE -Wall -Wextra -Wpedantic)
        target_compile_definitions(${name}_test PRIVATE MIRAGE_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
        add_test(NAME ${name} COMMAND ${name}_test)
    endforeach()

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
        set_target_properties(quickfix PROPERTIES SYSTEM ON)
        add_executable(quickfix_test tests/quickfix_test.cpp)
        target_link_libraries(quickfix_test PRIVATE quickfix)
        target_compile_options(quickfix_test PRIVATE -Wall -Wextra -Wpedantic)
        target_compile_definitions(
            quickfix_test PRIVATE MIRAGE_SERVER_PATH="$<TARGET_FILE:mirage_server>"
                                          QUICKFIX_SPEC_DIR="${quickfix_SOURCE_DIR}/spec")
        # QuickFIX copies its headers into include/ during the build
        add_dependencies(
            quickfix_test mirage_server QUICKFIX_HEADERS_COPY QUICKFIX_ALLOCATOR_HEADERS_COPY)
        add_test(NAME quickfix COMMAND quickfix_test)
    endif()
endif()
