cmake_minimum_required(VERSION 3.21)
project(FrameDegen LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Frame Degen targets Windows x64 with MSVC")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# Release /MT matches nvsdk_ngx_s.lib. See docs/integration.md, "Machine and build inputs".
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

set(NGX_SDK_DIR "" CACHE PATH "DLSS SDK v310.9.16 root (external, never committed)")
set(NGX_RUNTIME "dev" CACHE STRING "nvngx_dlssg.dll flavour to copy beside the executable: dev or rel")

add_compile_options(/W4 /WX /permissive- /utf-8)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)

add_executable(FrameDegen src/main.cpp src/dlss.cpp src/capture.cpp src/motion.cpp src/panel.cpp)
target_link_libraries(FrameDegen PRIVATE d3d11 d3d12 d3dcompiler dxgi dwmapi gdi32 user32 shell32 windowsapp)

if(NGX_SDK_DIR)
  find_library(NGX_LIB nvsdk_ngx_s PATHS "${NGX_SDK_DIR}/lib/Windows_x86_64/x64" NO_DEFAULT_PATH REQUIRED)
  find_file(NGX_DLL nvngx_dlssg.dll PATHS "${NGX_SDK_DIR}/lib/Windows_x86_64/${NGX_RUNTIME}" NO_DEFAULT_PATH REQUIRED)
  target_compile_definitions(FrameDegen PRIVATE FRAMEDEGEN_DLSS)
  target_include_directories(FrameDegen SYSTEM PRIVATE "${NGX_SDK_DIR}/include")
  target_link_libraries(FrameDegen PRIVATE "${NGX_LIB}" advapi32)
  add_custom_command(TARGET FrameDegen POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${NGX_DLL}" "$<TARGET_FILE_DIR:FrameDegen>")
else()
  message(STATUS "Building without DLSS. Set NGX_SDK_DIR to enable it.")
endif()

enable_testing()
add_executable(policy_test tests/policy_test.cpp)
target_include_directories(policy_test PRIVATE src)
add_test(NAME policy COMMAND policy_test)
add_executable(meter_test tests/meter_test.cpp)
target_include_directories(meter_test PRIVATE src)
add_test(NAME meter COMMAND meter_test)
# WARP makes this independent of the GPU. No window is shown.
add_test(NAME viewer COMMAND FrameDegen --synthetic --warp --verify 240 --trace viewer-trace.csv)
add_test(NAME motion COMMAND FrameDegen --synthetic --estimate --warp --verify 12)
# Captures a window placed beyond every display. Needs DLSS hardware, so only DLSS builds have it.
if(NGX_SDK_DIR)
  add_executable(sample_window tests/sample_window.cpp)
  target_link_libraries(sample_window PRIVATE gdi32 user32)
  add_test(NAME window COMMAND sample_window $<TARGET_FILE:FrameDegen> --verify 600)
  add_test(NAME window_changes COMMAND sample_window --changes $<TARGET_FILE:FrameDegen> --verify 100000)
  set_tests_properties(window_changes PROPERTIES PASS_REGULAR_EXPRESSION "Off, viewer hidden.*Meter off.*window closed.*Restarts for a changed window 2,.*PASS: DLSS")
endif()
