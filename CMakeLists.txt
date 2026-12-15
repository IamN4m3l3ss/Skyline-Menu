cmake_minimum_required(VERSION 3.16)
project(Skyline C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(TP ${CMAKE_SOURCE_DIR}/third_party)
set(COMMON_DEFS WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE __USE_MINGW_ANSI_STDIO=1 _WIN32_WINNT=0x0A00
    ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD)

file(GLOB ZYCORE_SRC ${TP}/zydis/dependencies/zycore/src/*.c ${TP}/zydis/dependencies/zycore/src/API/*.c)
file(GLOB ZYDIS_SRC ${TP}/zydis/src/*.c)
add_library(zydis STATIC ${ZYCORE_SRC} ${ZYDIS_SRC})
target_include_directories(zydis PUBLIC ${TP}/zydis/include ${TP}/zydis/dependencies/zycore/include PRIVATE ${TP}/zydis/src)
target_compile_definitions(zydis PUBLIC ${COMMON_DEFS})

set(WARN -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -Wno-missing-field-initializers)
set(LINK -static -static-libgcc -static-libstdc++)
set(OUT ${CMAKE_BINARY_DIR}/out)

# skyline.dll: the loader (the host loads it from a mods\ folder; never unloaded)
add_library(skyline SHARED src/loader/loader.cpp src/loader/hooks.cpp src/loader/gfx.cpp)
set_target_properties(skyline PROPERTIES PREFIX "" OUTPUT_NAME "skyline" RUNTIME_OUTPUT_DIRECTORY ${OUT})
target_include_directories(skyline PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(skyline PRIVATE zydis)
target_compile_options(skyline PRIVATE ${WARN})
target_link_options(skyline PRIVATE ${LINK} -s)

# Dear ImGui (MIT, third_party/imgui) for the menu overlay; DX12 backend only (input is ours)
set(IMGUI_DIR ${TP}/imgui)
add_library(imgui STATIC ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp ${IMGUI_DIR}/backends/imgui_impl_dx12.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR})
target_compile_definitions(imgui PUBLIC ${COMMON_DEFS} IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS)

# skyline.core.dll: probe + MCP (reloadable)
file(GLOB CORE_SRC ${CMAKE_SOURCE_DIR}/src/core/*.cpp)
add_library(skyline_core SHARED ${CORE_SRC})
set_target_properties(skyline_core PROPERTIES PREFIX "" OUTPUT_NAME "skyline.core" RUNTIME_OUTPUT_DIRECTORY ${OUT})
target_include_directories(skyline_core PRIVATE ${CMAKE_SOURCE_DIR}/src ${TP})
target_link_libraries(skyline_core PRIVATE zydis imgui ws2_32)
target_compile_options(skyline_core PRIVATE ${WARN})
# miniaudio (third_party/miniaudio, public domain / MIT-0) for Skyline Radio: playback only, Windows backends
target_compile_definitions(skyline_core PRIVATE MA_NO_ENCODING MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_WASAPI
  MA_ENABLE_DSOUND MA_ENABLE_WINMM)
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/core/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")
target_link_options(skyline_core PRIVATE ${LINK} -s)
