# SPDX-License-Identifier: GPL-3.0-or-later
add_library(mkit_ymfm OBJECT
    ${ymfm_SOURCE_DIR}/src/ymfm_opn.cpp
    ${ymfm_SOURCE_DIR}/src/ymfm_adpcm.cpp
    ${ymfm_SOURCE_DIR}/src/ymfm_ssg.cpp)
target_include_directories(mkit_ymfm SYSTEM PRIVATE ${ymfm_SOURCE_DIR}/src)
target_compile_features(mkit_ymfm PRIVATE cxx_std_17)
set_target_properties(mkit_ymfm PROPERTIES POSITION_INDEPENDENT_CODE ON)

add_library(mkit
    ${PROJECT_SOURCE_DIR}/README.md
    Decode.h
    Disassembler.cpp
    Endian.h
    M68000.cpp ../include/mkit/M68000.h
    MegaDrive.cpp ../include/mkit/MegaDrive.h
    Sound.cpp Sound.h
    Vdp.cpp Vdp.h
    $<TARGET_OBJECTS:mkit_ymfm>)

add_library(MKit::MKit ALIAS mkit)
target_include_directories(mkit SYSTEM PRIVATE ${ymfm_SOURCE_DIR}/src)
target_include_directories(mkit PUBLIC
    "$<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>"
    "$<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>")
target_compile_features(mkit PUBLIC cxx_std_23)
target_link_libraries(mkit PRIVATE ZX::Kit)
if(CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    # The opcode table is decoded in a single constant evaluation.
    target_compile_options(mkit PRIVATE -fconstexpr-steps=64000000)
endif()
