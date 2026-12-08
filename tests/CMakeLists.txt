# SPDX-License-Identifier: GPL-3.0-or-later
add_executable(mkit-test core.cpp)
# ZxKit packs the ZIP archives the cartridge loader is tested with.
target_link_libraries(mkit-test PRIVATE MKit::MKit ZX::Kit)
target_include_directories(mkit-test PRIVATE ${PROJECT_SOURCE_DIR}/src)
add_test(NAME core COMMAND mkit-test)

if(NOT CMAKE_CROSSCOMPILING AND (MKIT_BUILD_TOOLS OR MKIT_BUILD_SDL OR MKIT_BUILD_MCP))
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    foreach(tool run sdl mcp)
        if(TARGET mkit-${tool})
            add_test(NAME ${tool} COMMAND ${Python3_EXECUTABLE}
                ${CMAKE_CURRENT_SOURCE_DIR}/frontends.py ${tool} $<TARGET_FILE:mkit-${tool}>)
        endif()
    endforeach()
endif()

add_executable(mkit-vectors EXCLUDE_FROM_ALL vectors.cpp)
target_link_libraries(mkit-vectors PRIVATE MKit::MKit)
