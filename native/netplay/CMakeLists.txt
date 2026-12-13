cmake_minimum_required(VERSION 3.20)
project(folder_sync_netplay LANGUAGES C CXX ASM_MASM)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

# libretro.h (MIT) is the copy the core step test already uses
set(LIBRETRO_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/core-step-test")
# Pinned third-party sources (MinHook, Dear ImGui, Opus, GameNetworkingSockets headers, miniz)
set(MULTIVOID_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/../../work/Multivoid/src/votv-coop/third_party" CACHE PATH "Pinned third-party source dependencies")
set(MINIZ_DIR "${MULTIVOID_DEPS}/miniz")

# Source file names compiled into the DLL (Opus's asserts name theirs) must not carry the builder's folders.
get_filename_component(TRIM_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../.." ABSOLUTE)
get_filename_component(TRIM_DEPS "${MULTIVOID_DEPS}" ABSOLUTE)
file(TO_NATIVE_PATH "${TRIM_ROOT}" TRIM_ROOT)
file(TO_NATIVE_PATH "${TRIM_DEPS}" TRIM_DEPS)
add_compile_options("$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${TRIM_DEPS}>" "$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${TRIM_ROOT}>")

add_library(netplay-minhook STATIC
    ${MULTIVOID_DEPS}/minhook/src/buffer.c ${MULTIVOID_DEPS}/minhook/src/hook.c
    ${MULTIVOID_DEPS}/minhook/src/trampoline.c ${MULTIVOID_DEPS}/minhook/src/hde/hde32.c
    ${MULTIVOID_DEPS}/minhook/src/hde/hde64.c)
target_include_directories(netplay-minhook PUBLIC ${MULTIVOID_DEPS}/minhook/include)

add_library(netplay-imgui STATIC
    ${MULTIVOID_DEPS}/imgui/imgui.cpp ${MULTIVOID_DEPS}/imgui/imgui_draw.cpp
    ${MULTIVOID_DEPS}/imgui/imgui_tables.cpp ${MULTIVOID_DEPS}/imgui/imgui_widgets.cpp
    ${MULTIVOID_DEPS}/imgui/backends/imgui_impl_win32.cpp
    ${MULTIVOID_DEPS}/imgui/backends/imgui_impl_dx11.cpp)
target_include_directories(netplay-imgui PUBLIC ${MULTIVOID_DEPS}/imgui ${MULTIVOID_DEPS}/imgui/backends)

set(BUILD_SHARED_LIBS OFF)
set(OPUS_BUILD_SHARED_LIBRARY OFF)
set(OPUS_STATIC_RUNTIME ON)
add_subdirectory(${MULTIVOID_DEPS}/opus opus EXCLUDE_FROM_ALL)

# The wrapper core (True Netplay builds only).
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/wrapper.cpp")
add_library(netplay-wrapper SHARED wrapper.cpp)
set_target_properties(netplay-wrapper PROPERTIES OUTPUT_NAME bsnes2014_balanced_libretro)
target_include_directories(netplay-wrapper PRIVATE ${LIBRETRO_INCLUDE})
target_compile_definitions(netplay-wrapper PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(netplay-wrapper PRIVATE /W4 /utf-8 /EHsc)
endif()

# Unified UE4SS mod DLL (VotV-TrueNetplay/dlls/main.dll): exports start_mod, uninstall_mod, and netplay_connect.
# Automatically pairs with VotV Folder Sync when present, or runs completely standalone with its own GNS hook & overlay.
if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/mod.cpp")
add_library(true-netplay SHARED
    mod_entry.cpp
    noop.asm
    emu_bridge.cpp
    standalone_net.cpp
    standalone_overlay.cpp
    emu_core.cpp
    vemu_guard.cpp
    media_video.cpp
    media_openh264.cpp
    media_audio.cpp
    mod.cpp
    ${MINIZ_DIR}/miniz.c)
set_target_properties(true-netplay PROPERTIES OUTPUT_NAME main)
target_include_directories(true-netplay PRIVATE
    ${LIBRETRO_INCLUDE}
    ${MINIZ_DIR}
    ../include
    ../third_party/openh264
    ${MULTIVOID_DEPS}/GameNetworkingSockets/include)
target_compile_definitions(true-netplay PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_compile_options(true-netplay PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/EHsc>)
target_link_libraries(true-netplay PRIVATE
    netplay-minhook netplay-imgui opus
    d3d11 dxgi d3dcompiler psapi version
    mfplat mfuuid wmcodecdspuuid ole32 winmm delayimp bcrypt xinput9_1_0)
target_link_options(true-netplay PRIVATE /DELAYLOAD:mfplat.dll /MAP)
endif()

# Standalone / pairable VEmu MP Video Streaming mod DLL (VotV-VEmuVideoStream/dlls/main.dll):
# live H.264/Opus streaming + P2-P4 controls without True Netplay local execution. Automatically yields & warns
# if VotV True Netplay is also installed, and auto-pairs with VotV Folder Sync when installed without True Netplay.
add_library(vemu-video-stream SHARED
    mod_entry.cpp
    noop.asm
    emu_bridge.cpp
    standalone_net.cpp
    standalone_overlay.cpp
    emu_core.cpp
    vemu_guard.cpp
    media_video.cpp
    media_openh264.cpp
    media_audio.cpp)
set_target_properties(vemu-video-stream PROPERTIES
    OUTPUT_NAME main
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/stream"
    ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/stream"
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/stream")
target_include_directories(vemu-video-stream PRIVATE
    ../include
    ../third_party/openh264
    ${MULTIVOID_DEPS}/GameNetworkingSockets/include)
target_compile_definitions(vemu-video-stream PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN VOTV_VIDEO_ONLY=1)
target_compile_options(vemu-video-stream PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/EHsc>)
target_link_libraries(vemu-video-stream PRIVATE
    netplay-minhook netplay-imgui opus
    d3d11 dxgi d3dcompiler psapi version
    mfplat mfuuid wmcodecdspuuid ole32 winmm delayimp bcrypt xinput9_1_0)
target_link_options(vemu-video-stream PRIVATE /DELAYLOAD:mfplat.dll /MAP)

if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/test.cpp")
add_executable(netplay-test test.cpp ${MINIZ_DIR}/miniz.c)
target_include_directories(netplay-test PRIVATE ${LIBRETRO_INCLUDE} ${MINIZ_DIR})
target_compile_definitions(netplay-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_compile_options(netplay-test PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/EHsc>)
target_link_libraries(netplay-test PRIVATE winmm)
endif()
