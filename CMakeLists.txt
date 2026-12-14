cmake_minimum_required(VERSION 3.25)

# SpatialDesk VLC 3.0 module (Phase 0 spike C). LGPL-2.1-or-later.
project(SpatialDeskVlcPlugin LANGUAGES C)

set(VLC_SDK "${CMAKE_CURRENT_SOURCE_DIR}/../../third_party/vlc-3.0.24-sdk" CACHE PATH "VLC SDK (from the vlc-<ver>-win64.7z build)")

add_library(spatialdesk_plugin SHARED spatialdesk_vlc.c)
# VLC loads lib<name>_plugin.dll from its plugin path.
set_target_properties(spatialdesk_plugin PROPERTIES PREFIX "lib" C_STANDARD 11)
target_include_directories(spatialdesk_plugin PRIVATE "${VLC_SDK}/include/vlc/plugins")
target_compile_definitions(spatialdesk_plugin PRIVATE __PLUGIN__ "MODULE_STRING=\"spatialdesk\"" _CRT_SECURE_NO_WARNINGS WIN32_LEAN_AND_MEAN)
target_link_libraries(spatialdesk_plugin PRIVATE "${VLC_SDK}/lib/libvlccore.lib" ws2_32)

if(MSVC)
  target_compile_options(spatialdesk_plugin PRIVATE /W3 /experimental:c11atomics /std:c11)
endif()
