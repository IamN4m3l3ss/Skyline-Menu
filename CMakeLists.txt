cmake_minimum_required(VERSION 3.16)
project(Skyline C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

# Debug: skyline.dll (loader) + skyline.core.dll (the menu, hot-reloadable), with the MCP server, GPU snapshots and
# research tools. Stable: one skyline.dll with the menu only. See build.sh.
option(SKYLINE_DEBUG "Build the debug version" ON)

set(TP ${CMAKE_SOURCE_DIR}/third_party)
set(COMMON_DEFS WIN32_LEAN_AND_MEAN NOMINMAX UNICODE _UNICODE __USE_MINGW_ANSI_STDIO=1 _WIN32_WINNT=0x0A00
    ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD SKYLINE_DEBUG=$<BOOL:${SKYLINE_DEBUG}>)

file(GLOB ZYCORE_SRC ${TP}/zydis/dependencies/zycore/src/*.c ${TP}/zydis/dependencies/zycore/src/API/*.c)
file(GLOB ZYDIS_SRC ${TP}/zydis/src/*.c)
add_library(zydis STATIC ${ZYCORE_SRC} ${ZYDIS_SRC})
target_include_directories(zydis PUBLIC ${TP}/zydis/include ${TP}/zydis/dependencies/zycore/include PRIVATE ${TP}/zydis/src)
target_compile_definitions(zydis PUBLIC ${COMMON_DEFS})

set(WARN -Wall -Wextra -Wno-unused-parameter -Wno-cast-function-type -Wno-missing-field-initializers)
set(LINK -static -static-libgcc -static-libstdc++)
set(OUT ${CMAKE_BINARY_DIR}/out)

# Dear ImGui (MIT, third_party/imgui) for the menu overlay; DX12 backend only (input is ours)
set(IMGUI_DIR ${TP}/imgui)
add_library(imgui STATIC ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
  ${IMGUI_DIR}/imgui_widgets.cpp ${IMGUI_DIR}/backends/imgui_impl_dx12.cpp)
target_include_directories(imgui PUBLIC ${IMGUI_DIR})
target_compile_definitions(imgui PUBLIC ${COMMON_DEFS} IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS)

# Lua 5.4 (MIT, third_party/lua) for scripts: the library only
file(GLOB LUA_SRC ${TP}/lua/*.c)
set_source_files_properties(${LUA_SRC} PROPERTIES LANGUAGE CXX)  # errors as exceptions
add_library(lualib STATIC ${LUA_SRC})
target_compile_options(lualib PRIVATE -w)

# Everything but the loader
set(CORE_SRC)
set(CORE_PARTS core game menu features render radio lua)
if(SKYLINE_DEBUG)
  list(APPEND CORE_PARTS debug)
endif()
foreach(part ${CORE_PARTS})
  file(GLOB part_src CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/${part}/*.cpp)
  list(APPEND CORE_SRC ${part_src})
endforeach()
set(LOADER_SRC src/loader/loader.cpp src/loader/hooks.cpp src/loader/gfx.cpp)

if(SKYLINE_DEBUG)
  add_library(skyline SHARED ${LOADER_SRC})  # never unloaded
  add_library(skyline_core SHARED ${CORE_SRC})
  set_target_properties(skyline_core PROPERTIES OUTPUT_NAME "skyline.core")
  set(TARGETS skyline skyline_core)
  set(MENU_TARGET skyline_core)
else()
  add_library(skyline SHARED ${LOADER_SRC} ${CORE_SRC})
  target_link_options(skyline PRIVATE -Wl,--exclude-all-symbols)  # a DLL without exports would export everything
  set(TARGETS skyline)
  set(MENU_TARGET skyline)
endif()
foreach(t ${TARGETS})
  set_target_properties(${t} PROPERTIES PREFIX "" RUNTIME_OUTPUT_DIRECTORY ${OUT})
  target_include_directories(${t} PRIVATE ${CMAKE_SOURCE_DIR}/src)
  target_link_libraries(${t} PRIVATE zydis)
  target_compile_options(${t} PRIVATE ${WARN})
  target_link_options(${t} PRIVATE ${LINK} -s)
endforeach()
target_include_directories(${MENU_TARGET} PRIVATE ${TP})
target_link_libraries(${MENU_TARGET} PRIVATE imgui lualib ws2_32)
# miniaudio (third_party/miniaudio, public domain / MIT-0) for Skyline Radio: playback only, Windows backends
target_compile_definitions(${MENU_TARGET} PRIVATE MA_NO_ENCODING MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_WASAPI
  MA_ENABLE_DSOUND MA_ENABLE_WINMM)
set_source_files_properties(${CMAKE_SOURCE_DIR}/src/radio/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")
if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/modloader)  # not in every copy of the source
  add_subdirectory(modloader)
endif()
