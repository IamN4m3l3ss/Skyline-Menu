# skyline.so: the menu as a mod for PengVIn, built with the system's compiler.
cmake_minimum_required(VERSION 3.16)
project(SkylinePengVIn C CXX)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
get_filename_component(SRC ${CMAKE_SOURCE_DIR} DIRECTORY)
set(TP ${SRC}/../third_party)

set(FILES)
foreach(part core game menu features radio pengvin)
  file(GLOB part_src CONFIGURE_DEPENDS ${SRC}/${part}/*.cpp)
  list(APPEND FILES ${part_src})
endforeach()
list(REMOVE_ITEM FILES ${SRC}/game/probe.cpp)  # pengvin/probe.cpp
add_library(skyline MODULE ${FILES} ${TP}/imgui/imgui.cpp ${TP}/imgui/imgui_draw.cpp ${TP}/imgui/imgui_tables.cpp
  ${TP}/imgui/imgui_widgets.cpp)
set_target_properties(skyline PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden C_VISIBILITY_PRESET hidden
  VISIBILITY_INLINES_HIDDEN ON LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/out)
target_include_directories(skyline PRIVATE ${SRC}/pengvin/include ${SRC} ${TP} ${TP}/imgui)
target_compile_definitions(skyline PRIVATE SKYLINE_DEBUG=0 IMGUI_DISABLE_DEMO_WINDOWS IMGUI_DISABLE_DEBUG_TOOLS
  MA_NO_ENCODING MA_ENABLE_ONLY_SPECIFIC_BACKENDS MA_ENABLE_PULSEAUDIO MA_ENABLE_ALSA)
target_compile_options(skyline PRIVATE -include ${SRC}/pengvin/include/glibc.h -fno-gnu-unique -O2 -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
set_source_files_properties(${SRC}/radio/miniaudio_impl.cpp PROPERTIES COMPILE_OPTIONS "-w")
target_link_options(skyline PRIVATE -static-libgcc -static-libstdc++ -Wl,--version-script=${SRC}/pengvin/exports.map -Wl,-z,defs -s)
target_link_libraries(skyline PRIVATE pthread dl m)
