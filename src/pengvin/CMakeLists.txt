# skyline.so: the menu as a mod for PengVIn, built with the system's compiler.
cmake_minimum_required(VERSION 3.16)
project(SkylinePengVIn C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
get_filename_component(SRC ${CMAKE_SOURCE_DIR} DIRECTORY)
set(TP ${SRC}/../third_party)

option(SKYLINE_PV_DEV "skyline.so loads skyline.core.so and reloads it when it changes" OFF)

set(FILES)
foreach(part core game menu features radio lua pengvin)
  file(GLOB part_src CONFIGURE_DEPENDS ${SRC}/${part}/*.cpp)
  list(APPEND FILES ${part_src})
endforeach()
list(REMOVE_ITEM FILES ${SRC}/game/probe.cpp)  # pengvin/probe.cpp
set(IMGUI ${TP}/imgui/imgui.cpp ${TP}/imgui/imgui_draw.cpp ${TP}/imgui/imgui_tables.cpp ${TP}/imgui/imgui_widgets.cpp)

# Lua 5.4 (MIT, third_party/lua): the library only, POSIX + dlopen.
file(GLOB LUA_SRC ${TP}/lua/*.c)
set_source_files_properties(${LUA_SRC} PROPERTIES LANGUAGE CXX)  # errors as exceptions
add_library(lualib STATIC ${LUA_SRC})
set_target_properties(lualib PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
target_compile_definitions(lualib PRIVATE LUA_USE_POSIX LUA_USE_DLOPEN)
target_compile_options(lualib PRIVATE -w)

function(skyline_lib name map)
  add_library(${name} MODULE ${ARGN})
  set_target_properties(${name} PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
  target_include_directories(${name} PRIVATE ${SRC}/pengvin/include ${SRC} ${TP} ${TP}/imgui)
  target_compile_definitions(${name} PRIVATE SKYLINE_DEBUG=0 SKYLINE_PV_DEV=$<BOOL:${SKYLINE_PV_DEV}> IMGUI_DISABLE_DEMO_WINDOWS
    IMGUI_DISABLE_DEBUG_TOOLS MA_NO_ENCODING MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_PULSEAUDIO MA_ENABLE_ALSA)
  target_compile_options(${name} PRIVATE -include ${SRC}/pengvin/include/glibc.h -fno-gnu-unique -O2 -Wall -Wextra
    -Wno-unused-parameter -Wno-missing-field-initializers)
  target_link_options(${name} PRIVATE -static-libgcc -static-libstdc++ -Wl,--version-script=${SRC}/pengvin/${map} -Wl,-z,defs -s)
  target_link_libraries(${name} PRIVATE lualib pthread dl m)
endfunction()
set_source_files_properties(${SRC}/radio/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")

if(SKYLINE_PV_DEV)
  # skyline.so: only the host side, so it never has to change while the game runs.
  skyline_lib(skyline exports.map ${SRC}/pengvin/host.cpp ${SRC}/pengvin/compat.cpp)
  list(REMOVE_ITEM FILES ${SRC}/pengvin/host.cpp ${SRC}/pengvin/probe.cpp ${SRC}/pengvin/compat_debug.cpp)
  # The core with the MCP server and the research tools (game/probe.cpp instead of the menu's part of it).
  file(GLOB ZYCORE_SRC ${TP}/zydis/dependencies/zycore/src/*.c ${TP}/zydis/dependencies/zycore/src/API/*.c)
  file(GLOB ZYDIS_SRC ${TP}/zydis/src/*.c)
  add_library(zydis STATIC ${ZYCORE_SRC} ${ZYDIS_SRC})
  set_target_properties(zydis PROPERTIES C_VISIBILITY_PRESET hidden POSITION_INDEPENDENT_CODE ON)
  target_include_directories(zydis PUBLIC ${TP}/zydis/include ${TP}/zydis/dependencies/zycore/include PRIVATE ${TP}/zydis/src)
  target_compile_definitions(zydis PUBLIC ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD)
  target_compile_options(zydis PRIVATE -w)
  skyline_lib(skyline.core core.map ${FILES} ${IMGUI} ${SRC}/game/probe.cpp ${SRC}/pengvin/compat_debug.cpp
    ${SRC}/debug/mcp.cpp ${SRC}/debug/nearby.cpp)
  target_compile_definitions(skyline.core PRIVATE SKYLINE_MCP=1)
  target_link_libraries(skyline.core PRIVATE zydis)
else()
  list(REMOVE_ITEM FILES ${SRC}/pengvin/compat_debug.cpp)
  skyline_lib(skyline exports.map ${FILES} ${IMGUI})
endif()
