cmake_minimum_required(VERSION 3.24)
project(ChipWrite VERSION 0.9.0 LANGUAGES C CXX)

# Link the C++ runtime statically, so the programs run without a redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)  # the downloaded libraries too
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
option(CHIPWRITE_CODECS "OGG and FLAC export (downloads the Xiph libraries)" ON)
option(CHIPWRITE_XP "Leave out what Windows XP lacks: MP3, AAC and video export" OFF)
option(CHIPWRITE_GUI "Build the graphical player (downloads SDL3 and Dear ImGui)" ON)

if(MINGW)  # nothing to install beside the programs
  add_link_options(-static)
  if(CHIPWRITE_XP)
    add_link_options(-Wl,--major-os-version,5,--minor-os-version,1,--major-subsystem-version,5,--minor-subsystem-version,1)
  endif()
endif()

add_library(chipcore STATIC
  src/core/config.cpp src/core/consoles.cpp src/core/encode.cpp src/core/effects.cpp src/core/engines.cpp src/core/eq.cpp src/core/files.cpp src/core/impulse.cpp src/core/inflate.cpp src/core/metronome.cpp src/core/spc.cpp src/core/vgm.cpp src/core/chipexport.cpp src/core/xmwrite.cpp src/core/pack.cpp src/core/library.cpp src/core/tune.cpp src/core/tracker.cpp
    src/core/nsf.cpp src/core/skin.cpp src/core/gbs.cpp src/core/midiwrite.cpp src/core/presets.cpp src/core/midiin.cpp src/core/playlist.cpp src/core/update.cpp src/core/visual.cpp src/core/instruments.cpp src/core/midi.cpp src/core/player.cpp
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

target_compile_definitions(chipcore PUBLIC CHIPWRITE_VERSION="${PROJECT_VERSION}")
if(WIN32)
  target_link_libraries(chipcore PUBLIC ole32 winmm winhttp)
  if(CHIPWRITE_XP)
    target_compile_definitions(chipcore PRIVATE CW_NO_MF)
  else()  # MP3, AAC and video come from Media Foundation
    target_link_libraries(chipcore PUBLIC mfplat mfreadwrite mfuuid)
  endif()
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
  target_link_libraries(chipcore PRIVATE vorbisfile vorbisenc vorbis ogg FLAC)
  target_compile_definitions(chipcore PRIVATE CW_XIPH)
endif()

add_executable(chipwrite-render src/cli/main.cpp)
target_link_libraries(chipwrite-render PRIVATE chipcore)
if(MINGW)
  target_link_options(chipwrite-render PRIVATE -municode)  # it uses wmain
endif()

enable_testing()
add_executable(core_tests tests/test_core.cpp)
target_link_libraries(core_tests PRIVATE chipcore)
# One test per group in tests/test_core.cpp, so they can run side by side.
foreach(group
    regressions listsAndSettings timeAndCurves singing moduleExport cartridgeChips
    compressedFiles skinFiles modules libraryAndFading instruments composing
    editingAndSaving mixing updates consoleSound playlistAndVisuals soundOptions hardwareLimits noteEffects chipExport video
    exports engines soundFonts extraFeatures playback famicomSet amigaSet
    snesSet genesisSet gameBoySet gbaSet x16Set triangleSet
    commodore64Set pcEngineSet masterSystemSet)
  add_test(NAME ${group} COMMAND core_tests ${group})
endforeach()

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
    src/gui/editor.cpp
    src/gui/designer.cpp
    src/gui/visuals.cpp
    src/gui/librarytab.cpp
    src/gui/lang.cpp src/gui/skinview.cpp
    src/gui/shell.cpp
    ${imgui_SOURCE_DIR}/imgui.cpp
    ${imgui_SOURCE_DIR}/imgui_draw.cpp
    ${imgui_SOURCE_DIR}/imgui_tables.cpp
    ${imgui_SOURCE_DIR}/imgui_widgets.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdl3.cpp
    ${imgui_SOURCE_DIR}/backends/imgui_impl_sdlrenderer3.cpp)
  if(WIN32)
    enable_language(RC)
    target_sources(chipwrite PRIVATE src/gui/chipwrite.rc)  # the icon
  endif()
  target_include_directories(chipwrite PRIVATE ${imgui_SOURCE_DIR} ${imgui_SOURCE_DIR}/backends)
  target_link_libraries(chipwrite PRIVATE chipcore SDL3::SDL3-static)
endif()

if(MINGW AND CHIPWRITE_XP AND CMAKE_SIZEOF_VOID_P EQUAL 4)  # see xpcompat.c
  foreach(program chipwrite-render core_tests chipwrite)
    if(TARGET ${program})
      target_sources(${program} PRIVATE src/core/xpcompat.c)
    endif()
  endforeach()
endif()
