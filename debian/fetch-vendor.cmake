# SPDX-License-Identifier: GPL-3.0-or-later
cmake_minimum_required(VERSION 3.30)
include("${CMAKE_CURRENT_LIST_DIR}/../cmake/Dependencies.cmake")

function(fetch_vendor directory archive_root url sha256)
    set(vendor "${CMAKE_CURRENT_LIST_DIR}/vendor")
    set(destination "${vendor}/${directory}")
    set(stamp "${destination}/.build-source-sha256")
    if(EXISTS "${stamp}")
        file(READ "${stamp}" installed_sha256)
        if(installed_sha256 STREQUAL sha256)
            return()
        endif()
    endif()

    set(stage "${CMAKE_CURRENT_LIST_DIR}/../build-debian/vendor-download/${directory}")
    file(MAKE_DIRECTORY "${stage}")
    file(DOWNLOAD "${url}" "${stage}/source.tar.gz"
        EXPECTED_HASH "SHA256=${sha256}" TLS_VERIFY ON TIMEOUT 180)
    set(patterns)
    foreach(path IN LISTS ARGN)
        list(APPEND patterns "${archive_root}/${path}")
    endforeach()
    file(ARCHIVE_EXTRACT INPUT "${stage}/source.tar.gz" DESTINATION "${stage}"
        PATTERNS ${patterns})
    file(WRITE "${stage}/${archive_root}/.build-source-sha256" "${sha256}")
    file(REMOVE_RECURSE "${destination}")
    file(RENAME "${stage}/${archive_root}" "${destination}")
    file(REMOVE_RECURSE "${stage}")
endfunction()

fetch_vendor(ymfm "ymfm-${MKIT_YMFM_REV}" "${MKIT_YMFM_URL}" "${MKIT_YMFM_SHA256}" src LICENSE)
fetch_vendor(mcppp "MCPpp-${MKIT_MCPPP_REV}" "${MKIT_MCPPP_URL}" "${MKIT_MCPPP_SHA256}"
    CMakeLists.txt cmake include LICENSE)
