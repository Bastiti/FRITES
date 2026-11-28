cmake_minimum_required(VERSION 3.15)
project(TetraCustomizer CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Link the C/C++ runtime statically so the exe runs on a clean PC without the
# Visual C++ Redistributable.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded")
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

set(IMGUI third_party/imgui)

add_executable(TetraCustomizer WIN32
  src/main.cpp
  src/backend.cpp
  ${IMGUI}/imgui.cpp
  ${IMGUI}/imgui_draw.cpp
  ${IMGUI}/imgui_tables.cpp
  ${IMGUI}/imgui_widgets.cpp
  ${IMGUI}/backends/imgui_impl_dx11.cpp
  ${IMGUI}/backends/imgui_impl_win32.cpp
)

target_include_directories(TetraCustomizer PRIVATE
  ${IMGUI} ${IMGUI}/backends src)

target_link_libraries(TetraCustomizer PRIVATE
  d3d11 dxgi d3dcompiler comdlg32 winmm)

if(MSVC)
  target_compile_options(TetraCustomizer PRIVATE /utf-8 /W3 /EHsc)
  target_compile_definitions(TetraCustomizer PRIVATE _CRT_SECURE_NO_WARNINGS UNICODE _UNICODE)
endif()

# Put the final exe at the project root (next to its output folder), not in build/.
set_target_properties(TetraCustomizer PROPERTIES
  RUNTIME_OUTPUT_DIRECTORY         "${CMAKE_SOURCE_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_SOURCE_DIR}"
  RUNTIME_OUTPUT_DIRECTORY_DEBUG   "${CMAKE_SOURCE_DIR}")
