# SPDX-License-Identifier: GPL-3.0-or-later
include(CMakePackageConfigHelpers)

set_target_properties(mkit PROPERTIES EXPORT_NAME MKit)
install(TARGETS mkit EXPORT MKitTargets)
install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/mkit DESTINATION "${CMAKE_INSTALL_INCLUDEDIR}")
foreach(frontend IN ITEMS mkit-mcp mkit-run mkit-sdl)
    if(TARGET "${frontend}")
        install(TARGETS "${frontend}")
    endif()
endforeach()

set(mkit_package_dir "${CMAKE_INSTALL_LIBDIR}/cmake/MKit")
configure_package_config_file(${CMAKE_CURRENT_LIST_DIR}/MKitConfig.cmake.in
    "${PROJECT_BINARY_DIR}/MKitConfig.cmake"
    INSTALL_DESTINATION "${mkit_package_dir}")
write_basic_package_version_file("${PROJECT_BINARY_DIR}/MKitConfigVersion.cmake"
    COMPATIBILITY SameMinorVersion)
install(EXPORT MKitTargets NAMESPACE MKit:: DESTINATION "${mkit_package_dir}")
install(FILES "${PROJECT_BINARY_DIR}/MKitConfig.cmake"
              "${PROJECT_BINARY_DIR}/MKitConfigVersion.cmake"
    DESTINATION "${mkit_package_dir}")
