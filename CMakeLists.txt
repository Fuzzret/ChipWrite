cmake_minimum_required(VERSION 3.24)
project(ChipWrite VERSION 0.3 LANGUAGES C CXX)

# Link the C++ runtime statically, so the programs run without a redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)  # the downloaded libraries too
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(CHIPWRITE_CODECS "OGG and FLAC export (downloads the Xiph libraries)" ON)
option(CHIPWRITE_GUI "Build the graphical player (downloads SDL3 and Dear ImGui)" ON)

add_library(chipcore STATIC
  src/core/config.cpp src/core/consoles.cpp src/core/encode.cpp src/core/effects.cpp src/core/engines.cpp src/core/midiin.cpp src/core/playlist.cpp src/core/visual.cpp src/core/instruments.cpp src/core/midi.cpp src/core/player.cpp
  src/core/soundfont.cpp src/core/synth.cpp src/core/text.cpp)
if(NOT WIN32)
  find_package(Iconv REQUIRED)
  target_link_libraries(chipcore PUBLIC Iconv::Iconv)
endif()
target_include_directories(chipcore PUBLIC src/core)
if(MSVC)
  target_compile_options(chipcore PRIVATE /W4 /utf-8)
else()
  target_compile_options(chipcore PRIVATE -Wall -Wextra)
endif()

if(WIN32)  # MP3 and AAC come from Media Foundation
  target_link_libraries(chipcore PUBLIC mfplat mfreadwrite mfuuid ole32 winmm)
endif()

if(CHIPWRITE_CODECS)  # OGG and FLAC
  include(FetchContent)
  set(BUILD_SHARED_LIBS OFF)
  set(BUILD_TESTING OFF)
  set(CMAKE_POLICY_VERSION_MINIMUM 3.5)  # libvorbis still asks for an older CMake
  set(BUILD_CXXLIBS OFF CACHE BOOL "" FORCE)
  set(BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
  set(BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  set(BUILD_DOCS OFF CACHE BOOL "" FORCE)
  set(INSTALL_MANPAGES OFF CACHE BOOL "" FORCE)
  set(WITH_OGG OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(Ogg
    GIT_REPOSITORY https://github.com/xiph/ogg.git
    GIT_TAG v1.3.6 GIT_SHALLOW TRUE OVERRIDE_FIND_PACKAGE)
  FetchContent_Declare(Vorbis
    GIT_REPOSITORY https://github.com/xiph/vorbis.git
    GIT_TAG v1.3.7 GIT_SHALLOW TRUE)
  FetchContent_Declare(FLAC
    GIT_REPOSITORY https://github.com/xiph/flac.git
    GIT_TAG 1.5.0 GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(Ogg Vorbis FLAC)
  target_link_libraries(chipcore PRIVATE vorbisenc vorbis ogg FLAC)
  target_compile_definitions(chipcore PRIVATE CW_XIPH)
endif()

add_executable(chipwrite-render src/cli/main.cpp)
target_link_libraries(chipwrite-render PRIVATE chipcore)

enable_testing()
add_executable(core_tests tests/test_core.cpp)
target_link_libraries(core_tests PRIVATE chipcore)
add_test(NAME core COMMAND core_tests)

if(CHIPWRITE_GUI)
  include(FetchContent)
  set(SDL_SHARED OFF CACHE BOOL "" FORCE)
  set(SDL_STATIC ON CACHE BOOL "" FORCE)
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.4.22 GIT_SHALLOW TRUE)
  FetchContent_Declare(imgui
    GIT_REPOSITORY https://github.com/ocornut/imgui.git
    GIT_TAG v1.92.9b GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(SDL3 imgui)

  add_executable(chipwrite WIN32
    src/gui/main.cpp
    src/gui/ui.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
  target_include_directories(chipwrite PRIVATE ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  target_link_libraries(chipwrite PRIVATE chipcore SDL3::SDL3-static)
endif()
