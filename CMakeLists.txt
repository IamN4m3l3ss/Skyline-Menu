# Skyline for PengVIn, built with the system's compiler.
#   release: one skyline.so
#   -DSKYLINE_DEV=ON: skyline.so (the loader) + skyline.core.so (the rest, loaded again when it changes; dev tools)
cmake_minimum_required(VERSION 3.20)
project(Skyline C CXX ASM)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# The same file whatever folder it is built in
add_compile_options(-ffile-prefix-map=${CMAKE_SOURCE_DIR}=. -ffile-prefix-map=${CMAKE_BINARY_DIR}=build)
option(SKYLINE_DEV "hot reload and the dev tools" OFF)

set(S ${CMAKE_SOURCE_DIR}/src)
set(TP ${CMAKE_SOURCE_DIR}/third_party)

set(LOADER ${S}/host/entry.cpp ${S}/host/hooks.cpp ${S}/host/hook_entry.S)
set(CORE)
foreach(part core game menu features radio lua gpu)
  file(GLOB part_src CONFIGURE_DEPENDS ${S}/${part}/*.cpp)
  list(APPEND CORE ${part_src})
endforeach()
list(APPEND CORE ${TP}/imgui/imgui.cpp ${TP}/imgui/imgui_draw.cpp ${TP}/imgui/imgui_tables.cpp ${TP}/imgui/imgui_widgets.cpp)
set_source_files_properties(${S}/radio/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")

# Lua 5.4 (MIT): the library only, built as C++ so its errors unwind our objects. Without the parts scripts don't get
# (sandbox.cpp): files, modules, debug, coroutines.
file(GLOB LUA_SRC ${TP}/lua/*.c)
list(FILTER LUA_SRC EXCLUDE REGEX "/(lua|luac|onelua|linit|liolib|loadlib|ldblib|lcorolib)\\.c$")
set_source_files_properties(${LUA_SRC} PROPERTIES LANGUAGE CXX)
add_library(lualib STATIC ${LUA_SRC})
# No programs, not even as unused code (the sandbox takes os.execute away as well)
target_compile_definitions(lualib PRIVATE LUA_USE_POSIX)
target_compile_options(lualib PRIVATE -w -include ${S}/lua/no_programs.h)

# Only the headers: the functions are found in the running game. The type is new in 1.4.346.
find_path(VULKAN_INCLUDE vulkan/vulkan_core.h HINTS ENV VULKAN_SDK PATH_SUFFIXES include)
set(VULKAN_NEW)
if(VULKAN_INCLUDE)
  file(STRINGS ${VULKAN_INCLUDE}/vulkan/vulkan_core.h VULKAN_NEW REGEX "VkDeviceMemoryImageCopyKHR" LIMIT_COUNT 1)
endif()
if(NOT VULKAN_NEW)
  set(found ${VULKAN_INCLUDE})
  unset(VULKAN_INCLUDE CACHE)  # look again next time
  message(FATAL_ERROR "Skyline needs the Vulkan headers, 1.4.346 or newer (found: ${found}). Newer ones: "
    "https://github.com/KhronosGroup/Vulkan-Headers, then: export VULKAN_SDK=<folder>")
endif()

function(skyline_lib name)
  add_library(${name} MODULE ${ARGN})
  set_target_properties(${name} PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden
    VISIBILITY_INLINES_HIDDEN ON LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
  target_include_directories(${name} PRIVATE ${S} ${TP} ${TP}/imgui)
  target_include_directories(${name} SYSTEM PRIVATE ${VULKAN_INCLUDE})
  target_compile_definitions(${name} PRIVATE SKYLINE_DEV=$<BOOL:${SKYLINE_DEV}> IMGUI_DISABLE_DEMO_WINDOWS
    IMGUI_DISABLE_DEBUG_TOOLS IMGUI_DISABLE_DEFAULT_SHELL_FUNCTIONS MA_NO_ENCODING MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_PULSEAUDIO MA_ENABLE_ALSA)
  # glibc.h: older symbol versions of four maths functions, so we load on systems with an older glibc
  target_compile_options(${name} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-include ${S}/host/glibc.h> -fno-gnu-unique -O2
    $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers>)
  target_link_options(${name} PRIVATE -static-libgcc -static-libstdc++ -Wl,-z,defs -Wl,--gc-sections)
  target_link_libraries(${name} PRIVATE pthread dl m)
endfunction()

if(SKYLINE_DEV)
  skyline_lib(skyline ${LOADER})
  target_link_options(skyline PRIVATE -Wl,--version-script=${S}/host/loader.map)

  # zydis (MIT) for the dev tools' disassembler
  file(GLOB ZYCORE_SRC ${TP}/zydis/dependencies/zycore/src/*.c ${TP}/zydis/dependencies/zycore/src/API/*.c)
  file(GLOB ZYDIS_SRC ${TP}/zydis/src/*.c)
  add_library(zydis STATIC ${ZYCORE_SRC} ${ZYDIS_SRC})
  target_include_directories(zydis PUBLIC ${TP}/zydis/include ${TP}/zydis/dependencies/zycore/include PRIVATE ${TP}/zydis/src)
  target_compile_definitions(zydis PUBLIC ZYDIS_STATIC_BUILD ZYCORE_STATIC_BUILD)
  target_compile_options(zydis PRIVATE -w)

  file(GLOB DEBUG_SRC CONFIGURE_DEPENDS ${S}/debug/*.cpp)
  skyline_lib(skyline.core ${CORE} ${DEBUG_SRC})
  target_link_options(skyline.core PRIVATE -Wl,--version-script=${S}/host/core.map)
  target_link_libraries(skyline.core PRIVATE lualib zydis)
else()
  skyline_lib(skyline ${LOADER} ${CORE})
  target_link_options(skyline PRIVATE -Wl,--version-script=${S}/host/loader.map -s)
  target_link_libraries(skyline PRIVATE lualib)
endif()
