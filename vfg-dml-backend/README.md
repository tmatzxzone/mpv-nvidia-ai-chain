# vfg-dml-backend (Veyra-NRVideo DirectML + HLSL VFG Port)

Standalone Windows DLL (`vfg_dml_backend.dll`) exposing a pure-C ABI (`include/vfg_dml_api.h`)
over [Veyra-NRVideo](https://github.com/Likely7/Veyra-NRVideo)'s `VfgAmdDmlBackend` so
`mpv-nvidia-ai-chain` can run NVIDIA Video Frame Generation (`FGXEMA32` High / `FGX_Medium`)
on **RTX 30-series (Ampere / SM86, e.g. RTX 3060)** without relying on NVIDIA's SM89-only CUDA kernels.

## How It Works on RTX 3060 (ABI v2 Zero-Copy Interop)

1. `mpv` tries the native CUDA `nvvfx` backend first. When `NvVFX_Load()` returns **`-1999`** (unsupported Ampere/SM86 kernel), `vfg_proc.c` automatically loads `vfg-dml\vfg_dml_backend.dll` via `LoadLibraryW` (so `mpv.exe` still launches if the DLLs are absent).
2. Reads the unmodified FP16 weights straight from `nvVFXVideoFrameGeneration.dll` (zero binary patching on disk or in memory) and builds the ONNX graphs in memory (`VfgEma32OnnxBuilder` for High / `VfgMediumOnnxBuilder` for Medium).
3. On **NVIDIA GPUs (`0x10DE`, including RTX 3060)**: executes via **ONNX Runtime 1.24.4 + DirectML 1.15.4** (`ortGraphReplay = true`) paired with the **10 SM 6.0 HLSL compute shaders** (integer multipliers `k=2..8`).
4. **Zero-copy CUDA↔D3D12 interop**: `vfg_dml_backend.dll` exports NT shared handles (`D3D12_HEAP_FLAG_SHARED` textures + `D3D12_FENCE_FLAG_SHARED` fence) via `vfg_dml_get_shared_handles()`. `vfg_proc.c` imports them with `cuImportExternalMemory` / `cuImportExternalSemaphore` and exchanges frames purely on GPU VRAM with D2D `cuMemcpy2DAsync` — zero system-RAM round-trip.
5. `vfg-status` reports which backend is active:
   `vfg-status: mode=active backend=dml src=23.98 k=2 out=47.95 cost=...ms`
6. On **AMD GPUs (`0x1002`)**: additionally supports Veyra's **native DirectML FL 6.3 + 5 SM 6.6 fused HLSL shaders**, with automatic fallback to ORT.
7. Runtime DLLs in `/content/vfg-dml` (exact SHA-256 match with Veyra-NRVideo):
   - `DirectML.dll` (1.15.4) — `9c9e6d822561c6c41b90e6994b3e8857cf1d66dbfb1e0c4c799c7c89b4e92da1`
   - `onnxruntime.dll` (1.24.4) — `e7eedec6a6f26dc39dc948276a75ef6d2bee3fff944d874ceed0bbd3b97bff40`
   - `onnxruntime_providers_shared.dll` — `265c8daf29637cb259cac8be9f08f2cd45f3883f0f0e4949cbfddd5b4cbec3b6`

> **Model & Tensor Contract:** No external `.onnx` file is required. `VfgEma32OnnxBuilder` (High) and
> `VfgMediumOnnxBuilder` (Medium) read FP16 weights directly from `nvVFXVideoFrameGeneration.dll`
> (user-supplied from NVIDIA Maxine VFX SDK 1.3; **not** in `/content/vfg-dml`).
> - Medium (`FGX_Medium`): backbone `img_1x [1,6,padH,padW]` → `attn1_ps [1,8,padH/2,padW/2]`, `attn2_ps [1,16,padH/4,padW/4]`; stage1 adds `img_4x [1,6,padH/4,padW/4]` + `timestep [1,1,1,1]` → `stage1_out [1,12,padH/4,padW/4]`; stage2 adds `img_2x [1,6,padH/2,padW/2]` + `mid_warp [1,24,padH/2,padW/2]` + `timestep [1,1,1,1]` → `stage2_out [1,12,padH/2,padW/2]`.
> - High (`FGXEMA32`): 9-segment hybrid FP16 backbone split at 8 shifted `7x7` window cross-attentions + split flow head (`flowB0`, `flowB1`).

## Expected Runtime Layout (next to `mpv.exe`)

```
mpv.exe
vfg-dml\
  vfg_dml_backend.dll
  DirectML.dll
  onnxruntime.dll
  onnxruntime_providers_shared.dll
  shaders\
    VfgAmdPreprocess.dxil
    ... (15 compiled .dxil files)
vsr-player\
  nvVFXVideoFrameGeneration.dll   (user-supplied from NVIDIA Maxine VFX SDK)
```

Optional environment overrides:
- `VFG_DML_ROOT` — override base directory (defaults to `mpv.exe` directory)
- `VFG_DML_DIR` — override folder containing `DirectML.dll` / `onnxruntime.dll`
- `VFG_DML_SHADERS_DIR` — override folder containing compiled `*.dxil` shaders
- `NV_VIDEO_EFFECTS_PATH` — override folder containing `nvVFXVideoFrameGeneration.dll`
- `VFG_DML_VERBOSE=1` — enable trace-level logging

## Building on Windows (MSVC + Windows 10/11 SDK with `dxc.exe`)

```powershell
cmake -S vfg-dml-backend -B build-vfg-dml -G Ninja `
  -DCMAKE_BUILD_TYPE=Release `
  -DDIRECTML_INCLUDE_DIR="C:/path/to/microsoft.ai.directml.1.15.4/include" `
  -DORT_INCLUDE_DIR="C:/path/to/microsoft.ml.onnxruntime.directml.1.24.4/build/native/include"
cmake --build build-vfg-dml
cmake --install build-vfg-dml --prefix dist-win
```

## Licensing & Attribution

- `VfgAmdDmlBackend`, `VfgDmlGraphBuilder`, `VfgEma32OnnxBuilder`, `VfgMediumOnnxBuilder`,
  `shaders/VfgAmd*.hlsl`, `shaders/VfgHudGuard.hlsli`, `shaders/HudPanel.hlsli`, and
  `src/gfx/FenceEventWait.h` are ported from **Veyra-NRVideo** (`GPL-3.0-only`).
- `third_party/directmlx/DirectMLX.h` is from Microsoft **DirectML** (`MIT` license, see
  `third_party/directmlx/LICENSE`).
