cmake_minimum_required(VERSION 3.24)
project(vfg_dml_backend LANGUAGES CXX)

if(NOT WIN32)
  message(FATAL_ERROR "vfg_dml_backend requires Windows (D3D12 + DirectML + ONNX Runtime + DXC).")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Paths to Microsoft.ML.OnnxRuntime.DirectML (1.24.4) and Microsoft.AI.DirectML (1.15.4) headers.
# Override via -DDIRECTML_INCLUDE_DIR=... -DORT_INCLUDE_DIR=...
set(DIRECTML_INCLUDE_DIR "" CACHE PATH "Path containing DirectML.h (Microsoft.AI.DirectML 1.15.4)")
set(ORT_INCLUDE_DIR "" CACHE PATH "Path containing onnxruntime_c_api.h and dml_provider_factory.h (ORT DirectML 1.24.4)")

if(NOT DIRECTML_INCLUDE_DIR OR NOT EXISTS "${DIRECTML_INCLUDE_DIR}/DirectML.h")
  message(FATAL_ERROR "Set DIRECTML_INCLUDE_DIR to the folder containing DirectML.h")
endif()
if(NOT ORT_INCLUDE_DIR OR NOT EXISTS "${ORT_INCLUDE_DIR}/onnxruntime_c_api.h")
  message(FATAL_ERROR "Set ORT_INCLUDE_DIR to the folder containing onnxruntime_c_api.h")
endif()

# Locate DXC (Windows Kits 10).
find_program(DXC_EXE dxc.exe)
if(NOT DXC_EXE)
  file(GLOB _kit_roots "$ENV{ProgramFiles\(x86\)}/Windows Kits/10/bin/*")
  if(_kit_roots)
    list(SORT _kit_roots ORDER DESCENDING)
    foreach(_root IN LISTS _kit_roots)
      if(EXISTS "${_root}/x64/dxc.exe")
        set(DXC_EXE "${_root}/x64/dxc.exe")
        break()
      endif()
    endforeach()
  endif()
endif()
if(NOT DXC_EXE)
  message(FATAL_ERROR "dxc.exe not found; install Windows 10/11 SDK or put dxc.exe on PATH.")
endif()

set(SHADER_INCLUDES
  "${CMAKE_CURRENT_SOURCE_DIR}/shaders/HudPanel.hlsli"
  "${CMAKE_CURRENT_SOURCE_DIR}/shaders/VfgHudGuard.hlsli"
)

set(DXIL_OUTPUTS "")

function(vfg_add_shader shader_name profile)
  set(src "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${shader_name}.hlsl")
  set(out "${CMAKE_CURRENT_BINARY_DIR}/shaders/${shader_name}.dxil")
  set(extra_flags "")
  if(profile STREQUAL "cs_6_6")
    list(APPEND extra_flags -enable-16bit-types)
  endif()
  add_custom_command(
    OUTPUT "${out}"
    COMMAND "${DXC_EXE}" -T "${profile}" -E main ${extra_flags}
            -O3 -Qstrip_debug -Qstrip_reflect
            -Fo "${out}" "${src}"
    DEPENDS "${src}" ${SHADER_INCLUDES}
    COMMENT "dxc ${profile} ${shader_name}.hlsl"
    VERBATIM
  )
  list(APPEND DXIL_OUTPUTS "${out}")
  set(DXIL_OUTPUTS "${DXIL_OUTPUTS}" PARENT_SCOPE)
endfunction()

# SM 6.0 shaders (used on NVIDIA RTX 30/40/50 ORT+DirectML path and AMD fallback).
foreach(_s
  VfgAmdPreprocess
  VfgAmdWindowCrossAttn
  VfgAmdFlowMidWarp
  VfgAmdFinalMerge
  VfgAmdShotChange
  VfgAmdMedPreprocess
  VfgAmdMedMidWarp
  VfgAmdMedFinalWarp
  VfgAmdMedWindowAttn
  VfgAmdMedExactGelu
)
  vfg_add_shader(${_s} cs_6_0)
endforeach()

# SM 6.6 shaders (used on AMD native DirectML FL 6.3 path).
foreach(_s
  VfgAmdHighDwGelu
  VfgAmdWindowCrossAttnCompact
  VfgAmdFinalMergeDirect
  VfgAmdFlowMidWarpSlot
  VfgAmdMedWindowAttnSm66
)
  vfg_add_shader(${_s} cs_6_6)
endforeach()

add_custom_target(vfg_dml_shaders ALL DEPENDS ${DXIL_OUTPUTS})

add_library(vfg_dml_backend SHARED
  src/VfgAmdDmlBackend.cpp
  src/VfgDmlGraphBuilder.cpp
  src/VfgEma32OnnxBuilder.cpp
  src/VfgMediumOnnxBuilder.cpp
  src/veyra_compat.cpp
  src/vfg_dml_c_api.cpp
)
add_dependencies(vfg_dml_backend vfg_dml_shaders)

target_compile_definitions(vfg_dml_backend PRIVATE
  VEYRA_HAS_VFG_AMD_DML=1
  VFG_DML_BACKEND_EXPORTS=1
  NOMINMAX
  WIN32_LEAN_AND_MEAN
  UNICODE
  _UNICODE
)

target_include_directories(vfg_dml_backend
  PUBLIC
    "${CMAKE_CURRENT_SOURCE_DIR}/include"
  PRIVATE
    "${CMAKE_CURRENT_SOURCE_DIR}/src"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/directmlx"
    "${DIRECTML_INCLUDE_DIR}"
    "${ORT_INCLUDE_DIR}"
)

target_link_libraries(vfg_dml_backend PRIVATE
  d3d12
  dxgi
  d3dcompiler
  ole32
  bcrypt
)

install(TARGETS vfg_dml_backend
  RUNTIME DESTINATION vfg-dml
  LIBRARY DESTINATION vfg-dml
  ARCHIVE DESTINATION lib
)
install(FILES ${DXIL_OUTPUTS} DESTINATION vfg-dml/shaders)
install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/include/vfg_dml_api.h" DESTINATION include)
