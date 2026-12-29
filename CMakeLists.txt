cmake_minimum_required(VERSION 3.24)
project(SheikahRecomp VERSION 0.1.6 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()

if(MSVC)
  message(FATAL_ERROR "Build with GCC from MSYS2 UCRT64 (see README.md); MSVC is not supported.")
endif()

set(SHEIKAH_GENERATED_DIR "${CMAKE_SOURCE_DIR}/generated" CACHE PATH "Output of tools/recompile.py")
set(SHEIKAH_GUEST_OPT "-O2" CACHE STRING "Optimisation level for the recompiled game code")
option(SHEIKAH_LTO "Link-time optimisation (-flto) for the game code and runtime" OFF)
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$")
  set(_guest_arch "-march=x86-64-v3")
  set(_program_arch "-march=x86-64-v2")
else()
  set(_guest_arch "")
  set(_program_arch "")
endif()
set(SHEIKAH_GUEST_ARCH "${_guest_arch}" CACHE STRING "Instruction set for the recompiled game code")
set(SHEIKAH_PROGRAM_ARCH "${_program_arch}" CACHE STRING "Instruction set for the program around the game code")
set(SHEIKAH_PGO "" CACHE STRING "Profile-guided optimisation: empty, generate or use")
set(SHEIKAH_PGO_DIR "${CMAKE_SOURCE_DIR}/pgo" CACHE PATH "Profile data written by a generate build and read by a use build")

find_package(SDL3 CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
find_package(Threads REQUIRED)

file(GLOB SHEIKAH_GUEST_SOURCES CONFIGURE_DEPENDS "${SHEIKAH_GENERATED_DIR}/fn_*.cpp")
if(NOT SHEIKAH_GUEST_SOURCES OR NOT EXISTS "${SHEIKAH_GENERATED_DIR}/table.cpp")
  message(FATAL_ERROR
    "No recompiled code in ${SHEIKAH_GENERATED_DIR}.\n"
    "Run: python tools/recompile.py <update>/code/U-King.rpx generated")
endif()

if(WIN32)
  set(_guest sheikah_guest)
  add_library(sheikah_guest OBJECT ${SHEIKAH_GUEST_SOURCES} "${SHEIKAH_GENERATED_DIR}/table.cpp")
else()
  if(NOT CMAKE_CXX_COMPILER_ID MATCHES "Clang")
    message(FATAL_ERROR "Build with Clang on this system (see README.md).")
  endif()
  set(_guest game)
  add_library(game MODULE ${SHEIKAH_GUEST_SOURCES} "${SHEIKAH_GENERATED_DIR}/table.cpp" runtime/include/game_library.cpp)
  set_target_properties(game PROPERTIES PREFIX "")
  target_compile_definitions(game PRIVATE PPC_SEPARATE_GAME=1)
  target_compile_options(game PRIVATE -fPIC -fvisibility=hidden -nostdinc++ -nostdlibinc
    "SHELL:-isystem \"${CMAKE_SOURCE_DIR}/runtime/include/alone\"")
  if(APPLE)
    set_target_properties(game PROPERTIES SUFFIX ".dylib")
    target_link_options(game PRIVATE -nostdlib "LINKER:-undefined,dynamic_lookup")
    target_link_libraries(game PRIVATE System)
  else()
    target_compile_options(game PRIVATE -fno-plt)
    target_link_options(game PRIVATE -nostdlib -fuse-ld=lld -Wl,-Bsymbolic -Wl,--gc-sections)
  endif()
endif()
target_include_directories(${_guest} PRIVATE runtime/include "${SHEIKAH_GENERATED_DIR}")
target_compile_options(${_guest} PRIVATE ${SHEIKAH_GUEST_OPT} ${SHEIKAH_GUEST_ARCH} -g0 -fwrapv -fno-strict-aliasing
  -ffp-contract=off -fno-math-errno -Wno-unused-label -Wno-unused-but-set-variable)
set_target_properties(${_guest} PROPERTIES UNITY_BUILD OFF)
if(SHEIKAH_LTO)
  target_compile_options(${_guest} PRIVATE -flto=auto -fno-fat-lto-objects)
endif()

add_executable(SheikahRecomp
  runtime/core/boot.cpp
  runtime/core/cards.cpp
  runtime/core/cli.cpp
  runtime/core/companion.cpp
  runtime/core/console.cpp
  runtime/core/hardware.cpp
  runtime/core/launcher_line.cpp
  runtime/core/loader.cpp
  runtime/core/log.cpp
  runtime/core/main.cpp
  runtime/core/memory.cpp
  runtime/core/platform.cpp
  runtime/core/ppc_runtime.cpp
  runtime/core/prepare.cpp
  runtime/core/recover.cpp
  runtime/core/region.cpp
  runtime/core/report.cpp
  runtime/core/settings.cpp
  runtime/core/steam.cpp
  runtime/core/words.cpp
  runtime/system/coreinit_mem.cpp
  runtime/system/coreinit_misc.cpp
  runtime/system/coreinit_thread.cpp
  runtime/system/fs.cpp
  runtime/system/gx2.cpp
  runtime/system/hle.cpp
  runtime/system/swkbd.cpp
  runtime/system/system_libs.cpp
  runtime/input/actions.cpp
  runtime/input/input.cpp
  runtime/input/keymouse.cpp
  runtime/mods/formats.cpp
  runtime/mods/mod_install.cpp
  runtime/mods/mod_merge.cpp
  runtime/mods/mod_notes.cpp
  runtime/mods/mod_options.cpp
  runtime/mods/mod_patches.cpp
  runtime/mods/mod_ukmm.cpp
  runtime/mods/mods.cpp
  runtime/mods/ukmm_records.cpp
  runtime/game/ground_colours.cpp
  runtime/game/achievements.cpp
  runtime/game/play.cpp
  runtime/game/play_dev.cpp
  runtime/game/play_devices.cpp
  runtime/game/play_extra.cpp
  runtime/game/play_hud.cpp
  runtime/game/play_menus.cpp
  runtime/game/play_options.cpp
  runtime/game/play_pointer.cpp
  runtime/game/play_prompts.cpp
  runtime/game/play_quick.cpp
  runtime/game/play_saves.cpp
  runtime/game/play_sensor.cpp
  runtime/game/saves.cpp
  runtime/game/saves_history.cpp
  runtime/game/tweaks.cpp
  runtime/game/world_data.cpp
  runtime/picture/picture.cpp
  runtime/sound/voices.cpp
  runtime/cemu/dirty.cpp
  runtime/os/os.cpp
)
if(WIN32)
  target_sources(SheikahRecomp PRIVATE $<TARGET_OBJECTS:sheikah_guest>)
  target_sources(SheikahRecomp PRIVATE runtime/os/os_windows.cpp runtime/os/crash_windows.cpp)
  enable_language(RC)
  target_sources(SheikahRecomp PRIVATE runtime/res/sheikah.rc runtime/res/glyphs.rc)
  set_target_properties(SheikahRecomp PROPERTIES WIN32_EXECUTABLE ON)
else()
  find_package(JPEG REQUIRED)
  target_sources(SheikahRecomp PRIVATE runtime/core/game_code.cpp runtime/os/os_posix.cpp runtime/os/crash_posix.cpp)
  target_compile_definitions(SheikahRecomp PRIVATE PPC_SEPARATE_GAME=1 PPC_RUNTIME=1 SHEIKAH_RES_DIR="${CMAKE_SOURCE_DIR}/runtime/res")
  target_link_libraries(SheikahRecomp PRIVATE JPEG::JPEG ${CMAKE_DL_LIBS})
  if(APPLE)
    set(CMAKE_INSTALL_RPATH "@executable_path/../Frameworks")
  else()
    target_link_options(SheikahRecomp PRIVATE -fuse-ld=lld -static-libgcc -static-libstdc++ "-Wl,--dynamic-list=${CMAKE_SOURCE_DIR}/cmake/game_symbols.txt")
    set(CMAKE_INSTALL_RPATH "$ORIGIN/lib")
  endif()
  set_target_properties(SheikahRecomp PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${CMAKE_INSTALL_RPATH}")
  add_dependencies(SheikahRecomp game)
endif()
target_include_directories(SheikahRecomp PRIVATE runtime runtime/include)
target_compile_definitions(SheikahRecomp PRIVATE SHEIKAH_VERSION="${PROJECT_VERSION}")
target_compile_options(SheikahRecomp PRIVATE -Wall -Wno-unused-function -fwrapv -fno-strict-aliasing
  $<$<NOT:$<CONFIG:Debug>>:-O2>)
if(SHEIKAH_LTO)
  target_compile_options(SheikahRecomp PRIVATE -flto=auto)
  target_link_options(SheikahRecomp PRIVATE -flto=auto -O2)
endif()
find_library(ZSTD_LIB zstd REQUIRED)
target_link_libraries(SheikahRecomp PRIVATE SDL3::SDL3 ZLIB::ZLIB Threads::Threads ${ZSTD_LIB})
if(WIN32)
  target_link_libraries(SheikahRecomp PRIVATE ole32 windowscodecs winhttp shell32 winmm synchronization ws2_32 advapi32 psapi gdi32)
  target_link_options(SheikahRecomp PRIVATE -static-libgcc -static-libstdc++ -Wl,--stack,8388608)
  get_filename_component(_tooldir "${CMAKE_CXX_COMPILER}" DIRECTORY)
  foreach(_dll dlss/nvngx_dlss.dll dlss/nvngx_dlssg.dll fsr/amd_fidelityfx_vk.dll xess/libxess.dll)
    if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/${_dll}")
      add_custom_command(TARGET SheikahRecomp POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_SOURCE_DIR}/third_party/${_dll}" "$<TARGET_FILE_DIR:SheikahRecomp>")
    endif()
  endforeach()
  foreach(_dll SDL3.dll libiconv-2.dll zlib1.dll libz-1.dll libwinpthread-1.dll)
    if(EXISTS "${_tooldir}/${_dll}")
      add_custom_command(TARGET SheikahRecomp POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_tooldir}/${_dll}" "$<TARGET_FILE_DIR:SheikahRecomp>")
    endif()
  endforeach()
endif()

option(SHEIKAH_LATTE "Build the Cemu Latte GPU layer" ON)
if(SHEIKAH_LATTE)
  include(cmake/cemu_latte.cmake)
  target_link_libraries(SheikahRecomp PRIVATE sheikah_latte)
  target_compile_definitions(SheikahRecomp PRIVATE SHEIKAH_LATTE=1)
  if(NOT WIN32)
    target_compile_definitions(sheikah_latte PRIVATE PPC_SEPARATE_GAME=1 PPC_RUNTIME=1)
  endif()
endif()

if(WIN32)
  add_custom_command(TARGET SheikahRecomp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -DEXE=$<TARGET_FILE:SheikahRecomp> -DDIRS=${_tooldir}
      -P "${CMAKE_SOURCE_DIR}/cmake/copy_dlls.cmake")
endif()

if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
  set(_pgo_generate -fprofile-generate=${SHEIKAH_PGO_DIR})
  set(_pgo_use -fprofile-use=${SHEIKAH_PGO_DIR}/sheikah.profdata -Wno-profile-instr-unprofiled
    -Wno-profile-instr-out-of-date -Wno-backend-plugin "SHELL:-mllvm -pgso=false")
  string(REGEX MATCHALL "/" _depth "${CMAKE_SOURCE_DIR}/")
  list(LENGTH _depth _depth)
  foreach(_t SheikahRecomp sheikah_latte)
    if(SHEIKAH_PGO AND TARGET ${_t})
      target_compile_options(${_t} PRIVATE "SHELL:-mllvm -static-func-strip-dirname-prefix=${_depth}")
    endif()
  endforeach()
else()
  set(_pgo_generate -fprofile-generate=${SHEIKAH_PGO_DIR} -fprofile-update=single)
  set(_pgo_use -fprofile-use=${SHEIKAH_PGO_DIR} -fprofile-partial-training -fprofile-correction
    -Wno-missing-profile -Wno-coverage-mismatch)
endif()
if(SHEIKAH_PGO STREQUAL "generate")
  foreach(_t ${_guest} SheikahRecomp sheikah_latte)
    if(TARGET ${_t})
      target_compile_options(${_t} PRIVATE ${_pgo_generate})
    endif()
  endforeach()
  if(CMAKE_CXX_COMPILER_ID STREQUAL "Clang")
    set(SHEIKAH_PROFILE_RT "" CACHE FILEPATH "clang_rt.profile-x86_64.lib of an LLVM release for Windows")
    set(_rt "${CMAKE_BINARY_DIR}/profile_rt")
    file(MAKE_DIRECTORY "${_rt}")
    configure_file("${SHEIKAH_PROFILE_RT}" "${_rt}/libclang_rt_profile.a" COPYONLY)
    execute_process(COMMAND ${CMAKE_AR} rcs "${_rt}/liblibcmt.a")
    execute_process(COMMAND ${CMAKE_AR} rcs "${_rt}/liboldnames.a")
    target_sources(SheikahRecomp PRIVATE cmake/clang_profile_rt.c)
    target_link_directories(SheikahRecomp PRIVATE "${_rt}")
    target_link_libraries(SheikahRecomp PRIVATE clang_rt_profile)
  else()
    target_link_options(SheikahRecomp PRIVATE -fprofile-generate=${SHEIKAH_PGO_DIR})
  endif()
  target_compile_definitions(SheikahRecomp PRIVATE SHEIKAH_PGO_GENERATE=1)
elseif(SHEIKAH_PGO STREQUAL "use")
  foreach(_t ${_guest} SheikahRecomp sheikah_latte)
    if(TARGET ${_t})
      target_compile_options(${_t} PRIVATE ${_pgo_use})
    endif()
  endforeach()
elseif(SHEIKAH_PGO)
  message(FATAL_ERROR "SHEIKAH_PGO must be empty, generate or use")
endif()

if(EXISTS "${CMAKE_SOURCE_DIR}/assets/seed")
  add_custom_command(TARGET SheikahRecomp POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory "${CMAKE_SOURCE_DIR}/assets/seed" "$<TARGET_FILE_DIR:SheikahRecomp>/seed")
endif()

option(SHEIKAH_BUILDER "Build Sheikah Builder, which compiles the game code on the player's PC" ON)
if(SHEIKAH_BUILDER)
  set(_imgui "${CMAKE_SOURCE_DIR}/third_party/imgui")
  add_executable(SheikahBuilder
    runtime/builder/builder.cpp
    runtime/builder/game_check.cpp
    runtime/os/os.cpp
    "${_imgui}/imgui.cpp" "${_imgui}/imgui_draw.cpp" "${_imgui}/imgui_tables.cpp" "${_imgui}/imgui_widgets.cpp"
    "${_imgui}/backends/imgui_impl_sdl3.cpp" "${_imgui}/backends/imgui_impl_sdlrenderer3.cpp")
  target_include_directories(SheikahBuilder PRIVATE runtime "${_imgui}" "${_imgui}/backends")
  target_compile_options(SheikahBuilder PRIVATE -O2 "-ffile-prefix-map=${CMAKE_SOURCE_DIR}/=" "-ffile-prefix-map=${CMAKE_BINARY_DIR}=.")
  target_link_libraries(SheikahBuilder PRIVATE SDL3::SDL3 Threads::Threads)
  if(WIN32)
    set_target_properties(SheikahBuilder PROPERTIES WIN32_EXECUTABLE ON)
    target_sources(SheikahBuilder PRIVATE runtime/builder/run_windows.cpp runtime/os/os_windows.cpp runtime/res/sheikah.rc)
    target_link_libraries(SheikahBuilder PRIVATE shell32 ole32 uuid winhttp winmm synchronization advapi32 psapi gdi32 dxgi user32)
    target_link_options(SheikahBuilder PRIVATE -s -static-libgcc -static-libstdc++)
  else()
    target_sources(SheikahBuilder PRIVATE runtime/builder/run_posix.cpp runtime/os/os_posix.cpp)
    target_compile_definitions(SheikahBuilder PRIVATE SHEIKAH_RES_DIR="${CMAKE_SOURCE_DIR}/runtime/res")
    target_link_libraries(SheikahBuilder PRIVATE ${CMAKE_DL_LIBS})
    set_target_properties(SheikahBuilder PROPERTIES BUILD_WITH_INSTALL_RPATH ON INSTALL_RPATH "${CMAKE_INSTALL_RPATH}")
    if(NOT APPLE)
      target_link_options(SheikahBuilder PRIVATE -fuse-ld=lld -static-libgcc -static-libstdc++)
    endif()
  endif()
endif()
