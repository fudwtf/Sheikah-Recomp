
set(CEMU_DIR "${CMAKE_SOURCE_DIR}/third_party/cemu")
set(CEMU_SRC "${CEMU_DIR}/src")
if(NOT EXISTS "${CEMU_SRC}/Cafe/HW/Latte")
  message(FATAL_ERROR "Cemu sources missing: run tools/fetch.ps1 (see README)")
endif()

find_package(fmt CONFIG REQUIRED)
find_package(glm CONFIG REQUIRED)
find_package(Boost REQUIRED)
find_package(glslang CONFIG REQUIRED)
find_package(PkgConfig)
find_library(ZSTD_LIB zstd REQUIRED)
if(NOT WIN32)
  find_package(OpenSSL REQUIRED)
  find_package(Threads REQUIRED)
  find_path(ZSTD_INCLUDE_DIR zstd.h REQUIRED)
  find_path(VULKAN_HEADERS_DIR vulkan/vulkan.h REQUIRED)
endif()

file(GLOB_RECURSE CEMU_LATTE_SOURCES CONFIGURE_DEPENDS
  "${CEMU_SRC}/Cafe/HW/Latte/*.cpp"
  "${CEMU_SRC}/Cafe/OS/libs/gx2/*.cpp"
  "${CEMU_SRC}/Cafe/OS/libs/snd_core/*.cpp"
  "${CEMU_SRC}/Cafe/OS/libs/h264_avc/*.cpp")
list(FILTER CEMU_LATTE_SOURCES EXCLUDE REGEX "/Renderer/(OpenGL|Metal)/")
list(FILTER CEMU_LATTE_SOURCES EXCLUDE REGEX "(GX2_AddrTest|LatteDecompilerEmitMSL|LatteToMtl)[^/]*\\.cpp$")
list(FILTER CEMU_LATTE_SOURCES EXCLUDE REGEX "/Core/LatteOverlay\\.cpp$")

set(CEMU_SHARED_SOURCES
  "${CEMU_SRC}/Cafe/OS/libs/TCL/TCL.cpp"
  "${CEMU_SRC}/Common/SysAllocator.cpp"
  "${CEMU_SRC}/Common/cpu_features.cpp"
  "${CEMU_SRC}/Cemu/FileCache/FileCache.cpp"
  "${CEMU_SRC}/util/helpers/Serializer.cpp"
  "${CEMU_SRC}/util/helpers/helpers.cpp"
  "${CEMU_SRC}/util/highresolutiontimer/HighResolutionTimer.cpp"
  "${CEMU_SRC}/util/SystemInfo/SystemInfo.cpp"
  "${CEMU_SRC}/imgui/imgui_impl_vulkan.cpp"
  "${CMAKE_SOURCE_DIR}/third_party/imgui/imgui.cpp"
  "${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_draw.cpp"
  "${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_tables.cpp"
  "${CMAKE_SOURCE_DIR}/third_party/imgui/imgui_widgets.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/input/gyro.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/input/motion.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/bench_hooks.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/benchmark.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/console_ui.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/devices.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/glyphs.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/keyboard.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/menu.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/overlay.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/quick_hints.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/menu/start.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/color.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/dlss.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/dynamic.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/effects.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/gen.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/grade.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/latency.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/light.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/mirror.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/post_aa.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/present.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/scene.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/sharper.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/taa.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/upscale.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/picture/vendor.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/sound/audio.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/cemu/cafe_libs.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/cemu/code_mods.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/cemu/glue.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/cemu/pipeline_parts.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/cemu/recorder.cpp"
  "${CMAKE_SOURCE_DIR}/runtime/cemu/shader_archive.cpp"
  "${CEMU_SRC}/Cafe/OS/libs/nn_nfp/nn_nfp.cpp"
  "${CEMU_SRC}/util/crypto/aes128.cpp"
  "${CEMU_SRC}/Cafe/GraphicPack/GraphicPack2.cpp"
  "${CEMU_SRC}/Cafe/GraphicPack/GraphicPack2Patches.cpp"
  "${CEMU_SRC}/Cafe/GraphicPack/GraphicPack2PatchesApply.cpp"
  "${CEMU_SRC}/Cafe/GraphicPack/GraphicPack2PatchesParser.cpp"
  "${CEMU_SRC}/util/IniParser/IniParser.cpp"
  "${CEMU_SRC}/Cemu/PPCAssembler/ppcAssembler.cpp"
  "${CEMU_SRC}/Cemu/ExpressionParser/ExpressionParser.cpp"
  "${CEMU_SRC}/Cafe/HW/Espresso/Interpreter/PPCInterpreterImpl.cpp"
  "${CEMU_SRC}/Cafe/HW/Espresso/Interpreter/PPCInterpreterFPU.cpp"
  "${CEMU_SRC}/Cafe/HW/Espresso/Interpreter/PPCInterpreterPS.cpp"
  "${CEMU_SRC}/Cafe/HW/Espresso/Interpreter/PPCInterpreterOPC.cpp")

if(WIN32)
  list(APPEND CEMU_SHARED_SOURCES
    "${CEMU_SRC}/Common/windows/platform.cpp"
    "${CEMU_SRC}/Common/windows/FileStream_win32.cpp"
    "${CEMU_SRC}/util/SystemInfo/SystemInfoWin.cpp")
else()
  list(APPEND CEMU_SHARED_SOURCES
    "${CEMU_SRC}/Common/unix/platform.cpp"
    "${CEMU_SRC}/Common/unix/FileStream_unix.cpp"
    "${CEMU_SRC}/util/SystemInfo/SystemInfoUnix.cpp")
  if(APPLE)
    list(APPEND CEMU_SHARED_SOURCES "${CEMU_SRC}/util/SystemInfo/SystemInfoMac.cpp")
  else()
    list(APPEND CEMU_SHARED_SOURCES "${CEMU_SRC}/util/SystemInfo/SystemInfoLinux.cpp")
  endif()
endif()

add_subdirectory("${CEMU_DIR}/dependencies/ih264d" "${CMAKE_BINARY_DIR}/ih264d" EXCLUDE_FROM_ALL)
target_compile_options(ih264d PRIVATE -O3 -w)
if(NOT CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$")
  target_compile_options(ih264d PRIVATE -mssse3 -msse4.2)
endif()

set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/third_party/smaa/SMAA.hlsl")
file(READ "${CMAKE_SOURCE_DIR}/third_party/smaa/SMAA.hlsl" _smaa_hex HEX)
string(REGEX REPLACE "([0-9a-f][0-9a-f])" "0x\\1," _smaa_hex "${_smaa_hex}")
file(WRITE "${CMAKE_BINARY_DIR}/generated_smaa/smaa_hlsl.inc" "${_smaa_hex}0x00\n")
file(GLOB _shaders CONFIGURE_DEPENDS "${CMAKE_SOURCE_DIR}/runtime/shaders/*.glsl")
set(_table "")
foreach(_file IN LISTS _shaders)
  set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${_file}")
  get_filename_component(_name "${_file}" NAME_WE)
  string(REGEX MATCH "^([0-9a-f]+)_([0-9a-f]+)_([vp])s_?([a-z]*)$" _ok "${_name}")
  if(NOT _ok)
    message(FATAL_ERROR "runtime/shaders/${_name}.glsl: the name must be <base>_<aux>_<vs|ps>[_<when>]")
  endif()
  set(_base "${CMAKE_MATCH_1}")
  set(_aux "${CMAKE_MATCH_2}")
  string(COMPARE EQUAL "${CMAKE_MATCH_3}" "v" _vertex)
  set(_when "Always")
  if(CMAKE_MATCH_4)
    string(SUBSTRING "${CMAKE_MATCH_4}" 0 1 _first)
    string(SUBSTRING "${CMAKE_MATCH_4}" 1 -1 _rest)
    string(TOUPPER "${_first}" _first)
    set(_when "${_first}${_rest}")
  endif()
  file(READ "${_file}" _text)
  string(APPEND _table "{ 0x${_base}ull, 0x${_aux}ull, ${_vertex}, When::${_when}, R\"GLSL(${_text})GLSL\" },\n")
endforeach()
file(WRITE "${CMAKE_BINARY_DIR}/generated_smaa/game_shaders.inc" "${_table}")
add_library(sheikah_latte STATIC ${CEMU_LATTE_SOURCES} ${CEMU_SHARED_SOURCES})
target_include_directories(sheikah_latte PRIVATE "${CMAKE_BINARY_DIR}/generated_smaa" "${CMAKE_SOURCE_DIR}/third_party/smaa/Textures")
if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/dlss/include/nvsdk_ngx_vk.h")
  target_include_directories(sheikah_latte SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/third_party/dlss/include")
endif()
foreach(_sdk fsr xess)
  if(EXISTS "${CMAKE_SOURCE_DIR}/third_party/${_sdk}/include")
    target_include_directories(sheikah_latte SYSTEM PRIVATE "${CMAKE_SOURCE_DIR}/third_party/${_sdk}/include")
  endif()
endforeach()
target_include_directories(sheikah_latte PRIVATE
  "${CMAKE_SOURCE_DIR}/runtime"
  "${CMAKE_SOURCE_DIR}/runtime/cemu"
  "${CMAKE_SOURCE_DIR}/runtime/picture"
  "${CMAKE_SOURCE_DIR}/runtime/include"
  "${CEMU_SRC}"
  "${CEMU_SRC}/Common"
  "${CEMU_SRC}/Cafe"
  "${CEMU_SRC}/gui/interface"
  "${CEMU_SRC}/imgui"
  "${CMAKE_SOURCE_DIR}/third_party/imgui"
  "${CMAKE_SOURCE_DIR}/third_party/imgui/backends")
file(GLOB SHADER_TRANSLATOR CONFIGURE_DEPENDS "${CEMU_SRC}/Cafe/HW/Latte/LegacyShaderDecompiler/*.cpp" "${CEMU_SRC}/Cafe/HW/Latte/LegacyShaderDecompiler/*.h*")
list(FILTER SHADER_TRANSLATOR EXCLUDE REGEX "MSL")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${SHADER_TRANSLATOR})
set(SHADER_TRANSLATOR_TEXT "")
foreach(one ${SHADER_TRANSLATOR})
  file(SHA256 "${one}" one_hash)
  string(APPEND SHADER_TRANSLATOR_TEXT "${one_hash}")
endforeach()
string(SHA256 SHADER_TRANSLATOR_ID "${SHADER_TRANSLATOR_TEXT}")
string(SUBSTRING "${SHADER_TRANSLATOR_ID}" 0 8 SHADER_TRANSLATOR_ID)
set_source_files_properties("${CEMU_SRC}/Cafe/HW/Latte/Renderer/RendererShader.cpp" PROPERTIES COMPILE_DEFINITIONS "SHEIKAH_SHADER_CODE_ID=0x${SHADER_TRANSLATOR_ID}u")

target_compile_definitions(sheikah_latte PRIVATE
  ENABLE_VULKAN VK_NO_PROTOTYPES
  $<$<BOOL:${WIN32}>:VK_USE_PLATFORM_WIN32_KHR> $<$<BOOL:${WIN32}>:WIN32_LEAN_AND_MEAN> $<$<BOOL:${WIN32}>:NOMINMAX>
  $<$<BOOL:${APPLE}>:VK_ENABLE_BETA_EXTENSIONS>
  EMULATOR_VERSION_MAJOR=2 EMULATOR_VERSION_MINOR=6 EMULATOR_VERSION_PATCH=0 EMULATOR_HASH=a53cf0e
  SHEIKAH_RECOMP=1
  "IMGUI_USER_CONFIG=\"menu/imgui_config.h\"")
target_compile_options(sheikah_latte PRIVATE
  -include "${CEMU_SRC}/Common/precompiled.h"
  -O2 ${SHEIKAH_PROGRAM_ARCH} -ffp-contract=off -g0 -fpermissive -w -fno-strict-aliasing)
target_include_directories(sheikah_latte PRIVATE $<TARGET_PROPERTY:SDL3::SDL3,INTERFACE_INCLUDE_DIRECTORIES>)
target_link_libraries(sheikah_latte PUBLIC fmt::fmt glm::glm Boost::headers glslang::glslang)
if(TARGET glslang::SPIRV)
  target_link_libraries(sheikah_latte PUBLIC glslang::SPIRV)
endif()
target_link_libraries(sheikah_latte PUBLIC ih264d SDL3::SDL3 ${ZSTD_LIB})
if(WIN32)
  target_link_libraries(sheikah_latte PUBLIC crypto ZLIB::ZLIB ws2_32 gdi32 psapi ntdll)
else()
  target_include_directories(sheikah_latte SYSTEM PRIVATE "${ZSTD_INCLUDE_DIR}" "${VULKAN_HEADERS_DIR}")
  target_link_libraries(sheikah_latte PUBLIC OpenSSL::Crypto ZLIB::ZLIB Threads::Threads ${CMAKE_DL_LIBS})
endif()

option(SHEIKAH_DIFFTEST "Build the differential instruction tester" OFF)
if(SHEIKAH_DIFFTEST AND EXISTS "${CMAKE_SOURCE_DIR}/tools/difftest/cases.cpp")
  set(_itp "${CEMU_SRC}/Cafe/HW/Espresso/Interpreter")
  add_library(sheikah_cemu_itp STATIC
    "${CMAKE_SOURCE_DIR}/tools/difftest/cemu_ref.cpp"
    "${_itp}/PPCInterpreterImpl.cpp" "${_itp}/PPCInterpreterFPU.cpp"
    "${_itp}/PPCInterpreterPS.cpp" "${_itp}/PPCInterpreterMain.cpp" "${_itp}/PPCInterpreterOPC.cpp")
  target_include_directories(sheikah_cemu_itp PRIVATE $<TARGET_PROPERTY:sheikah_latte,INCLUDE_DIRECTORIES>
    "${CMAKE_SOURCE_DIR}/tools/difftest")
  target_compile_definitions(sheikah_cemu_itp PRIVATE $<TARGET_PROPERTY:sheikah_latte,COMPILE_DEFINITIONS>)
  target_compile_options(sheikah_cemu_itp PRIVATE -include "${CEMU_SRC}/Common/precompiled.h"
    -O2 ${SHEIKAH_GUEST_ARCH} -ffp-contract=off -g0 -fpermissive -w -fno-strict-aliasing)
  add_executable(sheikah_difftest EXCLUDE_FROM_ALL
    "${CMAKE_SOURCE_DIR}/tools/difftest/difftest.cpp"
    "${CMAKE_SOURCE_DIR}/tools/difftest/cases.cpp"
    "${CMAKE_SOURCE_DIR}/tools/difftest/stubs.cpp"
    "${CMAKE_SOURCE_DIR}/runtime/core/ppc_runtime.cpp")
  target_include_directories(sheikah_difftest PRIVATE runtime runtime/include runtime/core tools/difftest)
  target_compile_definitions(sheikah_difftest PRIVATE PPC_DYNAMIC_GUEST_MEM)
  target_compile_options(sheikah_difftest PRIVATE ${SHEIKAH_GUEST_OPT} ${SHEIKAH_GUEST_ARCH} -g0 -fwrapv
    -fno-strict-aliasing -ffp-contract=off -fno-math-errno -Wno-unused-label -Wno-unused-but-set-variable)
  target_link_libraries(sheikah_difftest PRIVATE sheikah_cemu_itp fmt::fmt)
  target_link_options(sheikah_difftest PRIVATE $<$<BOOL:${WIN32}>:-static-libgcc> $<$<BOOL:${WIN32}>:-static-libstdc++>)
endif()
