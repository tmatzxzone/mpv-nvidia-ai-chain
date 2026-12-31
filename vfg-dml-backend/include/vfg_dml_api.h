/* Pure-C ABI for the optional Veyra-derived DirectML + HLSL VFG backend.
 * Designed so mpv's C video filters (vfg_proc.c / vf_vfg.c) can load
 * vfg_dml_backend.dll dynamically without any C++ ABI dependency.
 *
 * SPDX-License-Identifier: GPL-3.0-only
 */
#ifndef VFG_DML_API_H
#define VFG_DML_API_H

#include <stddef.h>
#include <stdint.h>

#ifdef _WIN32
#  ifdef VFG_DML_BACKEND_EXPORTS
#    define VFG_DML_API __declspec(dllexport)
#  else
#    define VFG_DML_API __declspec(dllimport)
#  endif
#else
#  define VFG_DML_API
#endif

#ifdef __cplusplus
extern "C" {
#endif

#define VFG_DML_ABI_VERSION 2

typedef struct vfg_dml_handle vfg_dml_handle;

typedef enum vfg_dml_format {
    VFG_DML_FMT_RGBA8    = 0, /* DXGI_FORMAT_R8G8B8A8_UNORM */
    VFG_DML_FMT_RGB10A2  = 1, /* DXGI_FORMAT_R10G10B10A2_UNORM */
} vfg_dml_format;

typedef enum vfg_dml_quality {
    VFG_DML_QUALITY_MEDIUM = 1, /* FGX_Medium (540/720/864/1080p) */
    VFG_DML_QUALITY_HIGH   = 2, /* FGXEMA32   (540/480/448/416/384p) */
} vfg_dml_quality;

typedef struct vfg_dml_config {
    uint32_t abi_version;      /* Must be VFG_DML_ABI_VERSION */
    const wchar_t *runtime_root; /* Folder containing vfg-dml/ and/or vsr-player/ (NULL = exe dir) */
    uint32_t width;
    uint32_t height;
    uint32_t format;           /* enum vfg_dml_format */
    uint32_t multiplier;       /* 2..8 */
    uint32_t flow_resolution;  /* High: 384/416/448/480/540; Medium: 540/720/864/1080 */
    uint32_t quality;          /* enum vfg_dml_quality */
    uint32_t adapter_vendor;   /* 0 = auto (prefer NVIDIA 0x10DE / AMD 0x1002) */
} vfg_dml_config;

/* Returns VFG_DML_ABI_VERSION. */
VFG_DML_API uint32_t vfg_dml_abi_version(void);

/* Returns non-zero if DirectML.dll + onnxruntime.dll + nvVFXVideoFrameGeneration.dll
 * + compiled .dxil shaders are all present under runtime_root (NULL = exe dir). */
VFG_DML_API int vfg_dml_is_available(const wchar_t *runtime_root, uint32_t quality);

/* Creates a standalone D3D12 device/queue + VfgAmdDmlBackend instance.
 * Returns NULL on failure (details logged to stderr). */
VFG_DML_API vfg_dml_handle *vfg_dml_create(const vfg_dml_config *cfg);

/* Uploads an input frame (tightly packed or pitched row bytes) into slot parity (0 or 1).
 * reset != 0 marks the pair as a history reset. Returns 1 on success, 0 on failure. */
VFG_DML_API int vfg_dml_push_frame(vfg_dml_handle *h,
                                   const void *pixels,
                                   uint32_t row_pitch_bytes,
                                   uint32_t parity,
                                   int reset);

/* Generates subframe in [1, multiplier-1] and reads back the resulting 4-bpp image
 * into dst (row pitch dst_pitch_bytes). Returns 1 on success, 0 on failure. */
VFG_DML_API int vfg_dml_generate_frame(vfg_dml_handle *h,
                                       uint32_t parity,
                                       uint32_t subframe,
                                       uint32_t multiplier,
                                       int reset,
                                       void *dst,
                                       uint32_t dst_pitch_bytes);

/* NT shared handles for zero-copy CUDA <-> D3D12 interop (avoiding system RAM).
 * Caller imports each resource via cuImportExternalMemory
 * (CU_EXTERNAL_MEMORY_HANDLE_TYPE_D3D12_RESOURCE, CUDA_EXTERNAL_MEMORY_DEDICATED)
 * and fence_handle via cuImportExternalSemaphore
 * (CU_EXTERNAL_SEMAPHORE_HANDLE_TYPE_D3D12_FENCE).
 * Ownership of the returned HANDLEs remains with vfg_dml_handle; do NOT close them. */
typedef struct vfg_dml_shared_handles {
    void    *input_tex_handle;    /* NT handle for shared input texture (4 bpp, row-pitch aligned) */
    uint64_t input_alloc_bytes;   /* ID3D12Device::GetResourceAllocationInfo SizeInBytes */
    void    *output_tex_handle;   /* NT handle for shared output texture (4 bpp, UAV) */
    uint64_t output_alloc_bytes;  /* ID3D12Device::GetResourceAllocationInfo SizeInBytes */
    void    *fence_handle;        /* NT handle for shared ID3D12Fence */
    uint32_t width;
    uint32_t height;
    uint32_t format;              /* enum vfg_dml_format */
} vfg_dml_shared_handles;

/* Populates *out with shared D3D12 NT handles for zero-copy CUDA interop.
 * Returns 1 on success, 0 on failure (e.g. shared heap unavailable). */
VFG_DML_API int vfg_dml_get_shared_handles(vfg_dml_handle *h,
                                           vfg_dml_shared_handles *out);

/* GPU-only capture from the shared input texture after CUDA signals wait_fence_value.
 * Queues fence wait -> VfgAmdDmlBackend::capture -> fence signal(signal_fence_value).
 * Returns 1 on success, 0 on failure. Zero CPU wait. */
VFG_DML_API int vfg_dml_capture_shared(vfg_dml_handle *h,
                                       uint32_t parity,
                                       int reset,
                                       uint64_t wait_fence_value,
                                       uint64_t signal_fence_value);

/* GPU-only frame generation into the shared output texture after CUDA signals
 * wait_fence_value. Queues fence wait -> generate -> copyOutput ->
 * fence signal(signal_fence_value). Returns 1 on success, 0 on failure. */
VFG_DML_API int vfg_dml_generate_shared(vfg_dml_handle *h,
                                        uint32_t parity,
                                        uint32_t subframe,
                                        uint32_t multiplier,
                                        int reset,
                                        uint64_t wait_fence_value,
                                        uint64_t signal_fence_value);

/* Resets internal temporal state without tearing down the backend. */
VFG_DML_API void vfg_dml_reset(vfg_dml_handle *h);

/* Destroys the backend and releases D3D12 resources. Safe on NULL. */
VFG_DML_API void vfg_dml_destroy(vfg_dml_handle *h);

#ifdef __cplusplus
}
#endif

#endif /* VFG_DML_API_H */
