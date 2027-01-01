cmake_minimum_required(VERSION 3.24)
project(mpv_vfg_d3d12 LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "mpv_vfg_d3d12 requires Windows (D3D12 + DirectML + libmpv-2.dll).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

set(DIRECTML_INCLUDE_DIR "" CACHE PATH "Path containing DirectML.h (Microsoft.AI.DirectML 1.15.4)")
set(ORT_INCLUDE_DIR "" CACHE PATH "Path containing onnxruntime_c_api.h and dml_provider_factory.h (ORT DirectML 1.24.4)")

if(NOT DIRECTML_INCLUDE_DIR OR NOT EXISTS "${DIRECTML_INCLUDE_DIR}/DirectML.h")
  message(FATAL_ERROR "Set DIRECTML_INCLUDE_DIR to the folder containing DirectML.h")
endif()
if(NOT ORT_INCLUDE_DIR OR NOT EXISTS "${ORT_INCLUDE_DIR}/onnxruntime_c_api.h")
  message(FATAL_ERROR "Set ORT_INCLUDE_DIR to the folder containing onnxruntime_c_api.h")
endif()

set(BACKEND_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../vfg-dml-backend")

add_executable(mpv-vfg-d3d12 WIN32
  main.cpp
  "${BACKEND_DIR}/src/VfgAmdDmlBackend.cpp"
  "${BACKEND_DIR}/src/VfgDmlGraphBuilder.cpp"
  "${BACKEND_DIR}/src/VfgEma32OnnxBuilder.cpp"
  "${BACKEND_DIR}/src/VfgMediumOnnxBuilder.cpp"
  "${BACKEND_DIR}/src/veyra_compat.cpp"
)

target_compile_definitions(mpv-vfg-d3d12 PRIVATE
  VEYRA_HAS_VFG_AMD_DML=1
  NOMINMAX
  WIN32_LEAN_AND_MEAN
  UNICODE
  _UNICODE
)

target_include_directories(mpv-vfg-d3d12 PRIVATE
  "${BACKEND_DIR}/include"
  "${BACKEND_DIR}/src"
  "${BACKEND_DIR}/third_party/directmlx"
  "${DIRECTML_INCLUDE_DIR}"
  "${ORT_INCLUDE_DIR}"
)

target_link_libraries(mpv-vfg-d3d12 PRIVATE
  d3d12
  dxgi
  d3dcompiler
  ole32
  bcrypt
  shell32
  user32
)

install(TARGETS mpv-vfg-d3d12 RUNTIME DESTINATION .)
