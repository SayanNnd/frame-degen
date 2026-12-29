cmake_minimum_required(VERSION 3.21)
project(FrameUngen LANGUAGES CXX)

if(NOT MSVC OR NOT CMAKE_SIZEOF_VOID_P EQUAL 8)
  message(FATAL_ERROR "Frame Ungen targets Windows x64 with MSVC")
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

add_executable(FrameUngen src/main.cpp src/dlss.cpp)
target_link_libraries(FrameUngen PRIVATE d3d12 dxgi dwmapi gdi32 user32)

if(NGX_SDK_DIR)
  find_library(NGX_LIB nvsdk_ngx_s PATHS "${NGX_SDK_DIR}/lib/Windows_x86_64/x64" NO_DEFAULT_PATH REQUIRED)
  find_file(NGX_DLL nvngx_dlssg.dll PATHS "${NGX_SDK_DIR}/lib/Windows_x86_64/${NGX_RUNTIME}" NO_DEFAULT_PATH REQUIRED)
  target_compile_definitions(FrameUngen PRIVATE FRAMEUNGEN_DLSS)
  target_include_directories(FrameUngen SYSTEM PRIVATE "${NGX_SDK_DIR}/include")
  target_link_libraries(FrameUngen PRIVATE "${NGX_LIB}" advapi32)
  add_custom_command(TARGET FrameUngen POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${NGX_DLL}" "$<TARGET_FILE_DIR:FrameUngen>")
else()
  message(STATUS "Building without DLSS. Set NGX_SDK_DIR to enable it.")
endif()

enable_testing()
add_executable(policy_test tests/policy_test.cpp)
target_include_directories(policy_test PRIVATE src)
add_test(NAME policy COMMAND policy_test)
# WARP makes this independent of the GPU. No window is shown.
add_test(NAME viewer COMMAND FrameUngen --synthetic --warp --verify 240 --trace viewer-trace.csv)
