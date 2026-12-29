include(${CMAKE_CURRENT_LIST_DIR}/CPM.cmake)
CPMAddPackage("gh:fmtlib/fmt#11.2.0")
CPMAddPackage("gh:zeux/pugixml@1.15")
# sbeppc looks both up with find_package; their targets already exist, so empty configs satisfy it
file(WRITE ${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/fmt-config.cmake "")
file(WRITE ${CMAKE_FIND_PACKAGE_REDIRECTS_DIR}/pugixml-config.cmake "")
CPMAddPackage("gh:oleksandrkvl/sbepp#1.8.0")
include(${sbepp_SOURCE_DIR}/cmake/sbeppcHelpers.cmake)
