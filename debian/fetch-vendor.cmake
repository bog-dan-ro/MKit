# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.30)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/Dependencies.cmake")

set(sha256 9bcf001b30f53754c49cf2fb864792a64702b8aeebb105baa908ad5dd33f443f)
set(archive_root "ymfm-${MKIT_YMFM_REV}")
set(destination "${CMAKE_CURRENT_LIST_DIR}/vendor/ymfm")
set(stamp "${destination}/.build-source-sha256")
if(EXISTS "${stamp}" AND EXISTS "${destination}/src/ymfm_opn.cpp")
    file(READ "${stamp}" installed_sha256)
    if(installed_sha256 STREQUAL sha256)
        return()
    endif()
endif()

set(stage "${CMAKE_CURRENT_LIST_DIR}/../build-debian/vendor-download/ymfm")
file(MAKE_DIRECTORY "${CMAKE_CURRENT_LIST_DIR}/vendor" "${stage}")
file(DOWNLOAD "https://codeload.github.com/aaronsgiles/ymfm/tar.gz/${MKIT_YMFM_REV}"
    "${stage}/source.tar.gz" EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON TIMEOUT 180)
file(ARCHIVE_EXTRACT INPUT "${stage}/source.tar.gz" DESTINATION "${stage}"
    PATTERNS "${archive_root}/src" "${archive_root}/LICENSE")
file(WRITE "${stage}/${archive_root}/.build-source-sha256" "${sha256}")
file(REMOVE_RECURSE "${destination}")
file(RENAME "${stage}/${archive_root}" "${destination}")
file(REMOVE_RECURSE "${stage}")
