cmake_minimum_required(VERSION 3.20)
project(folder_sync_netplay LANGUAGES C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
# libretro.h (MIT) is the copy the core step test already uses
set(LIBRETRO_INCLUDE "${CMAKE_CURRENT_SOURCE_DIR}/../../tools/core-step-test")

# The wrapper core. It carries the real core's file name, so VEmu applies that core's own settings to it; it lives
# in our mod's folder and loads the player's real core from VEmu's folder.
add_library(netplay-wrapper SHARED wrapper.cpp)
set_target_properties(netplay-wrapper PROPERTIES OUTPUT_NAME bsnes2014_balanced_libretro)
target_include_directories(netplay-wrapper PRIVATE ${LIBRETRO_INCLUDE})
target_compile_definitions(netplay-wrapper PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(netplay-wrapper PRIVATE /W4 /utf-8 /EHsc)

# miniz (MIT) from the same pinned sources the addon builds against: unpacks a game from a ZIP
set(MULTIVOID_DEPS "${CMAKE_CURRENT_SOURCE_DIR}/../../work/Multivoid/src/votv-coop/third_party" CACHE PATH "Pinned third-party source dependencies")
set(MINIZ_DIR "${MULTIVOID_DEPS}/miniz")

# The true netplay mod's own DLL: the session rules and the guest's emulator. Folder Sync loads it from this mod's
# folder and talks to it through netplay_api.h; nlohmann/json (MIT) is Folder Sync's copy, headers only.
add_library(true-netplay SHARED mod.cpp ${MINIZ_DIR}/miniz.c)
target_include_directories(true-netplay PRIVATE ${LIBRETRO_INCLUDE} ${MINIZ_DIR} ../include)
target_compile_definitions(true-netplay PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_compile_options(true-netplay PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/EHsc>)
target_link_libraries(true-netplay PRIVATE winmm)
target_link_options(true-netplay PRIVATE /MAP) # true-netplay.map: turns a crash report's offset into a function name
add_executable(netplay-test test.cpp ${MINIZ_DIR}/miniz.c)
target_include_directories(netplay-test PRIVATE ${LIBRETRO_INCLUDE} ${MINIZ_DIR})
target_compile_definitions(netplay-test PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_compile_options(netplay-test PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/utf-8;/EHsc>)
target_link_libraries(netplay-test PRIVATE winmm)
