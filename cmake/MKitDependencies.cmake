# SPDX-License-Identifier: GPL-3.0-or-later
# Dependencies of the core library: ZxKit (Z80) and ymfm (YM2612).
find_package(zxkit 1.0 CONFIG)
if(NOT TARGET ZX::Kit)
    set(MKIT_INSTALL OFF)
    FetchContent_Declare(ZxKit
        GIT_REPOSITORY https://github.com/bog-dan-ro/ZxKit.git
        GIT_TAG f0842602cb473c836f0fb3e5bb33df2d60179ad8
        EXCLUDE_FROM_ALL)
    FetchContent_MakeAvailable(ZxKit)
endif()

FetchContent_Declare(ymfm
    GIT_REPOSITORY https://github.com/aaronsgiles/ymfm.git
    GIT_TAG 81aec25ccbb98f4873a255f7551ac4dadac59b4a
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(ymfm)
