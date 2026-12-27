# SPDX-License-Identifier: GPL-3.0-or-later
if(MKIT_BUILD_TOOLS)
    add_executable(mkit-run runner.cpp)
    target_link_libraries(mkit-run PRIVATE MKit::MKit)
endif()

if(MKIT_BUILD_SDL)
    find_package(SDL3 3.2 CONFIG QUIET)
    if(ANDROID)
        # There is no system SDL3 for Android: it is built from source and packaged in the APK
        # (see android/). A checkout can be supplied with FETCHCONTENT_SOURCE_DIR_SDL3.
        if(NOT TARGET SDL3::SDL3)
            set(SDL_STATIC OFF)
            set(SDL_SHARED ON)
            set(SDL_TEST_LIBRARY OFF)
            FetchContent_Declare(SDL3
                GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
                GIT_TAG release-3.4.0
                GIT_SHALLOW ON
                EXCLUDE_FROM_ALL)
            FetchContent_MakeAvailable(SDL3)
        endif()
        # SDLActivity loads libmain.so and calls its SDL_main().
        add_library(mkit-sdl SHARED sdl.cpp)
        set_target_properties(mkit-sdl PROPERTIES OUTPUT_NAME main)
    else()
        find_package(SDL3 3.2 REQUIRED CONFIG)
        add_executable(mkit-sdl sdl.cpp)
        if(WIN32)
            target_sources(mkit-sdl PRIVATE "${PROJECT_SOURCE_DIR}/packaging/windows/mkit.rc")
        endif()
    endif()
    target_link_libraries(mkit-sdl PRIVATE MKit::MKit SDL3::SDL3)
    # ZxKit's software screen filters (HQ, xBRZ, ...) are an optional part of ZxKit.
    if(TARGET ZX::VideoFilters)
        target_link_libraries(mkit-sdl PRIVATE ZX::VideoFilters)
        target_compile_definitions(mkit-sdl PRIVATE MKIT_VIDEO_FILTERS)
    endif()
    if(ANDROID OR MKIT_SDL_TOUCH_UI)
        target_compile_definitions(mkit-sdl PRIVATE MKIT_TOUCH_UI)
    endif()
endif()

if(MKIT_BUILD_MCP)
    find_package(Boost 1.92 REQUIRED COMPONENTS json)
    find_package(PNG REQUIRED)
    find_package(MCPpp 0.1 CONFIG COMPONENTS core)
    if(NOT TARGET mcp::mcpp)
        FetchContent_Declare(MCPpp
            GIT_REPOSITORY https://github.com/bog-dan-ro/MCPpp.git
            GIT_TAG 164a284ed5d77c9c4144791aa52e6c174c98ecb8
            EXCLUDE_FROM_ALL)
        FetchContent_MakeAvailable(MCPpp)
    endif()
    add_executable(mkit-mcp mcp.cpp)
    target_link_libraries(mkit-mcp PRIVATE MKit::MKit mcp::mcpp Boost::json PNG::PNG)
    target_compile_features(mkit-mcp PRIVATE cxx_std_26)
endif()
