cmake_minimum_required(VERSION 3.20)
project(crown_viz LANGUAGES CXX CUDA)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

include(FetchContent)
FetchContent_Declare(
  nlohmann_json
  URL https://github.com/nlohmann/json/releases/download/v3.11.2/json.tar.xz
)
FetchContent_MakeAvailable(nlohmann_json)

option(ENABLE_OPENGL "Build OpenGL/GLFW/GLAD rendering" ON)
option(ENABLE_CUDA "Build CUDA/cuFFT feature and particle pipeline" ON)

if (ENABLE_OPENGL)
  FetchContent_Declare(
    glfw
    URL https://github.com/glfw/glfw/releases/download/3.3.9/glfw-3.3.9.zip
  )
  FetchContent_MakeAvailable(glfw)
endif()

if (ENABLE_OPENGL)
  # ImGui for UI overlay (buttons, scopes) - vendored locally to avoid network fetch.
  set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui-1.90.8)
  add_library(imgui
    ${IMGUI_DIR}/imgui.cpp
    ${IMGUI_DIR}/imgui_demo.cpp
    ${IMGUI_DIR}/imgui_draw.cpp
    ${IMGUI_DIR}/imgui_tables.cpp
    ${IMGUI_DIR}/imgui_widgets.cpp
    ${IMGUI_DIR}/backends/imgui_impl_glfw.cpp
    ${IMGUI_DIR}/backends/imgui_impl_opengl3.cpp
  )
  target_include_directories(imgui PUBLIC
    ${IMGUI_DIR}
    ${IMGUI_DIR}/backends
  )
  target_compile_definitions(imgui PUBLIC IMGUI_IMPL_OPENGL_LOADER_GLEW)
  target_link_libraries(imgui PUBLIC glfw OpenGL::GL GLEW::GLEW)
endif()

add_executable(crown_viz
  src/main.cpp
  src/udp_receiver.cpp
)

target_include_directories(crown_viz PRIVATE src)
target_link_libraries(crown_viz PRIVATE nlohmann_json::nlohmann_json)

if (WIN32)
  target_link_libraries(crown_viz PRIVATE ws2_32)
endif()

find_package(Threads)
if (Threads_FOUND)
  target_link_libraries(crown_viz PRIVATE Threads::Threads)
endif()

# std::filesystem (needed on older GCC/Clang)
target_link_libraries(crown_viz PRIVATE stdc++fs)

if (ENABLE_CUDA)
  find_package(CUDAToolkit REQUIRED)
  enable_language(CUDA)
  set(CMAKE_CUDA_STANDARD 14)
  set(CMAKE_CUDA_STANDARD_REQUIRED ON)
  target_sources(crown_viz PRIVATE
    src/cuda_features.cu
    src/particles.cu
  )
  target_link_libraries(crown_viz PRIVATE CUDA::cudart CUDA::cufft)
  target_compile_definitions(crown_viz PRIVATE USE_CUDA)
endif()

if (ENABLE_OPENGL)
  find_package(OpenGL REQUIRED)
  find_package(GLEW REQUIRED)
  target_sources(crown_viz PRIVATE src/gl_app.cpp)
  target_link_libraries(crown_viz PRIVATE OpenGL::GL glfw GLEW::GLEW imgui)
  target_compile_definitions(crown_viz PRIVATE USE_OPENGL)
endif()
