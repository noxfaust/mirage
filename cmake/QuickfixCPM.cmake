include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)
CPMAddPackage(
    NAME quickfix
    GITHUB_REPOSITORY quickfix/quickfix
    GIT_TAG v1.16.0
    OPTIONS "QUICKFIX_SHARED_LIBS OFF" "QUICKFIX_EXAMPLES OFF" "QUICKFIX_TESTS OFF" "HAVE_SSL OFF"
            "HAVE_PYTHON3 OFF"
            # its default is lib/ in our source tree
            "QUICKFIX_LIB_OUTPUT_DIR ${CMAKE_BINARY_DIR}/lib")
# QuickFIX has undefined behaviour of its own; the sanitizers are for our code
target_compile_options(quickfix PRIVATE -fno-sanitize=all)
set_target_properties(quickfix PROPERTIES SYSTEM ON)
