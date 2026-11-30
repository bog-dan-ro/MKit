# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.30)
project(MKit VERSION 0.1.0 LANGUAGES C CXX)

option(MKIT_BUILD_TOOLS "Build the headless runner and terminal debugger" ${PROJECT_IS_TOP_LEVEL})
option(MKIT_BUILD_SDL "Build the SDL3 player" ${PROJECT_IS_TOP_LEVEL})
option(MKIT_BUILD_MCP "Build the MCP++ stdio server (requires C++26 reflection)" ${PROJECT_IS_TOP_LEVEL})
option(MKIT_BUILD_TESTS "Build MKit tests" ${PROJECT_IS_TOP_LEVEL})
option(MKIT_INSTALL "Install MKit using an installed ZxKit CMake package" OFF)

include(FetchContent)
include(GNUInstallDirs)
include(cmake/Dependencies.cmake)
if(MKIT_INSTALL)
    find_package(zxkit 1.0 REQUIRED CONFIG)
elseif(NOT TARGET ZX::Kit)
    # A SafeCpp package found inside ZxKit's subdirectory is scoped to that directory.
    if(NOT TARGET Safe::CPP)
        find_package(SafeCpp 1.0 QUIET CONFIG)
    endif()
    FetchContent_Declare(ZxKit
        URL https://codeload.github.com/bog-dan-ro/ZxKit/tar.gz/f0842602cb473c836f0fb3e5bb33df2d60179ad8
        URL_HASH SHA256=d19fd92f70fda0bb28df00f9740f7cf61ae22981c3216e42d81acb003b94dafc
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(ZxKit)
endif()

FetchContent_Declare(ymfm
    URL "${MKIT_YMFM_URL}"
    URL_HASH "SHA256=${MKIT_YMFM_SHA256}"
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(ymfm)
add_library(mkit_ymfm OBJECT
    ${ymfm_SOURCE_DIR}/src/ymfm_opn.cpp
    ${ymfm_SOURCE_DIR}/src/ymfm_adpcm.cpp
    ${ymfm_SOURCE_DIR}/src/ymfm_ssg.cpp)
target_include_directories(mkit_ymfm SYSTEM PRIVATE ${ymfm_SOURCE_DIR}/src)
target_compile_features(mkit_ymfm PRIVATE cxx_std_17)
set_target_properties(mkit_ymfm PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(mkit src/M68000.cpp src/Disassembler.cpp src/MegaDrive.cpp src/Vdp.cpp src/Sound.cpp
    $<TARGET_OBJECTS:mkit_ymfm>)
add_library(MKit::MKit ALIAS mkit)
target_include_directories(mkit SYSTEM PRIVATE ${ymfm_SOURCE_DIR}/src)
target_include_directories(mkit PUBLIC
    "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_features(mkit PUBLIC cxx_std_23)
target_link_libraries(mkit PUBLIC Safe::CPP PRIVATE ZX::Kit)

if(MKIT_BUILD_TOOLS)
    add_executable(mkit-run tools/runner.cpp)
    target_link_libraries(mkit-run PRIVATE MKit::MKit)
endif()
if(MKIT_BUILD_SDL)
    find_package(SDL3 3.2 REQUIRED CONFIG)
    add_executable(mkit-sdl tools/sdl.cpp)
    target_link_libraries(mkit-sdl PRIVATE MKit::MKit SDL3::SDL3)
endif()
if(MKIT_BUILD_MCP)
    find_package(Boost 1.92 REQUIRED COMPONENTS json)
    find_package(PNG REQUIRED)
    FetchContent_Declare(MCPpp
        URL "${MKIT_MCPPP_URL}"
        URL_HASH "SHA256=${MKIT_MCPPP_SHA256}"
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(MCPpp)
    add_executable(mkit-mcp tools/mcp.cpp)
    target_link_libraries(mkit-mcp PRIVATE MKit::MKit mcp::mcpp Boost::json PNG::PNG)
    target_compile_features(mkit-mcp PRIVATE cxx_std_26)
endif()
if(MKIT_INSTALL)
    include(CMakePackageConfigHelpers)

    set_target_properties(mkit PROPERTIES EXPORT_NAME MKit)
    install(TARGETS mkit EXPORT MKitTargets)
    install(DIRECTORY include/mkit DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
    foreach(frontend IN ITEMS mkit-mcp mkit-run mkit-sdl)
        if(TARGET "${frontend}")
            install(TARGETS "${frontend}")
        endif()
    endforeach()

    set(mkit_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/MKit")
    configure_package_config_file(cmake/MKitConfig.cmake.in
        "${CMAKE_CURRENT_BINARY_DIR}/MKitConfig.cmake"
        INSTALL_DESTINATION "${mkit_package_dir}")
    write_basic_package_version_file("${CMAKE_CURRENT_BINARY_DIR}/MKitConfigVersion.cmake"
        COMPATIBILITY SameMinorVersion)
    install(EXPORT MKitTargets NAMESPACE MKit:: DESTINATION "${mkit_package_dir}")
    install(FILES "${CMAKE_CURRENT_BINARY_DIR}/MKitConfig.cmake"
                  "${CMAKE_CURRENT_BINARY_DIR}/MKitConfigVersion.cmake"
        DESTINATION "${mkit_package_dir}")
endif()
if(MKIT_BUILD_TESTS)
    enable_testing()
    add_executable(mkit-test tests/core.cpp)
    target_link_libraries(mkit-test PRIVATE MKit::MKit)
    target_include_directories(mkit-test PRIVATE src)
    add_test(NAME core COMMAND mkit-test)
    if(NOT CMAKE_CROSSCOMPILING AND (MKIT_BUILD_TOOLS OR MKIT_BUILD_SDL OR MKIT_BUILD_MCP))
        find_package(Python3 REQUIRED COMPONENTS Interpreter)
        foreach(tool run sdl mcp)
            if(TARGET mkit-${tool})
                add_test(NAME ${tool} COMMAND ${Python3_EXECUTABLE}
                    ${CMAKE_CURRENT_SOURCE_DIR}/tests/frontends.py ${tool} $<TARGET_FILE:mkit-${tool}>)
            endif()
        endforeach()
    endif()
    add_executable(mkit-vectors EXCLUDE_FROM_ALL tests/vectors.cpp)
    target_link_libraries(mkit-vectors PRIVATE MKit::MKit)
endif()
