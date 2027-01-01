// Pure-C ABI bridge wrapping Veyra's VfgAmdDmlBackend with a standalone
// D3D12 device, command queue, fence, and staging upload/readback buffers.
// SPDX-License-Identifier: GPL-3.0-only

#include "vfg_dml_api.h"

#include "veyra/Log.h"
#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/pipeline/VfgAmdDmlBackend.h"

#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>
#include <format>
#include <memory>
#include <string>

using Microsoft::WRL::ComPtr;

struct vfg_dml_handle {
    veyra::gfx::D3D12DeviceContext ctx;
    veyra::pipeline::VfgAmdDmlBackend backend;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<ID3D12CommandAllocator> alloc;
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Fence> fence;
    HANDLE fenceEvent = nullptr;
    UINT64 fenceValue = 0;
    UINT64 lastLocalFence = 0;

    ComPtr<ID3D12Resource> inputTex;
    ComPtr<ID3D12Resource> outputTex;
    ComPtr<ID3D12Resource> uploadBuf;
    ComPtr<ID3D12Resource> readbackBuf;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 totalBytes = 0;

    HANDLE sharedInputHandle = nullptr;
    HANDLE sharedOutputHandle = nullptr;
    HANDLE sharedFenceHandle = nullptr;
    UINT64 inputAllocBytes = 0;
    UINT64 outputAllocBytes = 0;

    uint32_t width = 0;
    uint32_t height = 0;
    DXGI_FORMAT format = DXGI_FORMAT_R8G8B8A8_UNORM;
    uint32_t multiplier = 2;

    ~vfg_dml_handle() {
        waitIdle();
        backend.shutdown();
        if (sharedInputHandle) {
            CloseHandle(sharedInputHandle);
            sharedInputHandle = nullptr;
        }
        if (sharedOutputHandle) {
            CloseHandle(sharedOutputHandle);
            sharedOutputHandle = nullptr;
        }
        if (sharedFenceHandle) {
            CloseHandle(sharedFenceHandle);
            sharedFenceHandle = nullptr;
        }
        if (fenceEvent) {
            CloseHandle(fenceEvent);
            fenceEvent = nullptr;
        }
    }

    bool waitIdle() {
        if (!queue || !fence || !fenceEvent) return true;
        const UINT64 target = ++fenceValue;
        if (FAILED(queue->Signal(fence.Get(), target))) return false;
        if (fence->GetCompletedValue() >= target) return true;
        if (FAILED(fence->SetEventOnCompletion(target, fenceEvent))) return false;
        return WaitForSingleObject(fenceEvent, 5000) == WAIT_OBJECT_0;
    }

    bool submitAndWait() {
        if (FAILED(list->Close())) return false;
        ID3D12CommandList* lists[] = { list.Get() };
        queue->ExecuteCommandLists(1, lists);
        return waitIdle();
    }

    bool resetCmdList() {
        if (lastLocalFence > 0 && fence && fenceEvent &&
            fence->GetCompletedValue() < lastLocalFence) {
            if (FAILED(fence->SetEventOnCompletion(lastLocalFence, fenceEvent))) return false;
            if (WaitForSingleObject(fenceEvent, 5000) != WAIT_OBJECT_0) return false;
        }
        if (FAILED(alloc->Reset())) return false;
        return SUCCEEDED(list->Reset(alloc.Get(), nullptr));
    }
};

namespace {

bool createPreferredAdapter(uint32_t preferredVendor,
                            ComPtr<IDXGIAdapter1>& outAdapter,
                            veyra::gfx::AdapterInfo& outInfo) {
    ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

    for (UINT i = 0;; ++i) {
        ComPtr<IDXGIAdapter1> adapter;
        if (factory->EnumAdapterByGpuPreference(
                i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                IID_PPV_ARGS(&adapter)) == DXGI_ERROR_NOT_FOUND) {
            break;
        }
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc))) continue;
        if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (preferredVendor != 0 && desc.VendorId != preferredVendor) continue;
        if (desc.VendorId != 0x10DEu && desc.VendorId != 0x1002u) continue;

        outAdapter = adapter;
        outInfo.description = desc.Description;
        outInfo.vendorId = desc.VendorId;
        outInfo.vendorIdHex = std::format("0x{:04X}", desc.VendorId);
        return true;
    }
    return false;
}

void barrier(ID3D12GraphicsCommandList* list, ID3D12Resource* res,
             D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
    if (before == after) return;
    D3D12_RESOURCE_BARRIER b{};
    b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    b.Transition = { res, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
    list->ResourceBarrier(1, &b);
}

} // namespace

extern "C" {

VFG_DML_API uint32_t vfg_dml_abi_version(void) {
    return VFG_DML_ABI_VERSION;
}

VFG_DML_API int vfg_dml_is_available(const wchar_t* runtime_root, uint32_t quality) {
    const std::wstring root = runtime_root ? std::wstring(runtime_root) : std::wstring();
    const bool hasRt = veyra::pipeline::VfgAmdDmlBackend::dmlRuntimeAvailable();
    const bool hasModel = veyra::pipeline::VfgAmdDmlBackend::modelDllAvailable(root);
    const bool hasShaders = (quality == VFG_DML_QUALITY_MEDIUM)
                                ? veyra::pipeline::VfgAmdDmlBackend::mediumShadersAvailable()
                                : veyra::pipeline::VfgAmdDmlBackend::shadersAvailable();
    if (!hasRt || !hasModel || !hasShaders) {
        veyra::log::error("c-api",
            std::format("is_available(quality={}) false: dmlRuntime={} modelDll={} shaders={}",
                        quality, hasRt ? 1 : 0, hasModel ? 1 : 0, hasShaders ? 1 : 0));
        return 0;
    }
    return 1;
}

VFG_DML_API vfg_dml_handle* vfg_dml_create(const vfg_dml_config* cfg) {
    if (!cfg || cfg->abi_version != VFG_DML_ABI_VERSION) {
        veyra::log::error("c-api", "invalid config or ABI version mismatch");
        return nullptr;
    }
    if (cfg->width < 64 || cfg->height < 64 || cfg->multiplier < 2 || cfg->multiplier > 8) {
        veyra::log::error("c-api", "unsupported dimensions or multiplier");
        return nullptr;
    }

    auto h = std::make_unique<vfg_dml_handle>();
    h->width = cfg->width;
    h->height = cfg->height;
    h->multiplier = cfg->multiplier;
    h->format = (cfg->format == VFG_DML_FMT_RGB10A2)
                    ? DXGI_FORMAT_R10G10B10A2_UNORM
                    : DXGI_FORMAT_R8G8B8A8_UNORM;

    ComPtr<IDXGIAdapter1> adapter;
    veyra::gfx::AdapterInfo info;
    if (!createPreferredAdapter(cfg->adapter_vendor, adapter, info)) {
        veyra::log::error("c-api", "no compatible NVIDIA/AMD D3D12 adapter found");
        return nullptr;
    }

    ComPtr<ID3D12Device> device;
    if (FAILED(D3D12CreateDevice(adapter.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device)))) {
        veyra::log::error("c-api", "D3D12CreateDevice failed");
        return nullptr;
    }
    h->ctx.attach(device, info);

    D3D12_COMMAND_QUEUE_DESC qdesc{};
    qdesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    if (FAILED(device->CreateCommandQueue(&qdesc, IID_PPV_ARGS(&h->queue))) ||
        FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&h->alloc))) ||
        FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, h->alloc.Get(), nullptr, IID_PPV_ARGS(&h->list))) ||
        FAILED(h->list->Close()) ||
        FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_SHARED, IID_PPV_ARGS(&h->fence)))) {
        veyra::log::error("c-api", "failed to create D3D12 command objects");
        return nullptr;
    }
    h->fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!h->fenceEvent) return nullptr;

    D3D12_RESOURCE_DESC td{};
    td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
    td.Width = h->width;
    td.Height = h->height;
    td.DepthOrArraySize = 1;
    td.MipLevels = 1;
    td.Format = h->format;
    td.SampleDesc.Count = 1;

    D3D12_HEAP_PROPERTIES defaultHeap{};
    defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
    if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_SHARED, &td,
                                               D3D12_RESOURCE_STATE_COMMON, nullptr,
                                               IID_PPV_ARGS(&h->inputTex)))) {
        return nullptr;
    }
    h->inputAllocBytes = device->GetResourceAllocationInfo(0, 1, &td).SizeInBytes;
    td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
    if (FAILED(device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_SHARED, &td,
                                               D3D12_RESOURCE_STATE_COMMON, nullptr,
                                               IID_PPV_ARGS(&h->outputTex)))) {
        return nullptr;
    }
    h->outputAllocBytes = device->GetResourceAllocationInfo(0, 1, &td).SizeInBytes;

    // Create NT shared handles for zero-copy CUDA <-> D3D12 interop.
    // Non-fatal if the runtime does not expose them; staging API remains usable.
    if (FAILED(device->CreateSharedHandle(h->inputTex.Get(), nullptr, GENERIC_ALL, nullptr,
                                          &h->sharedInputHandle))) {
        h->sharedInputHandle = nullptr;
    }
    if (FAILED(device->CreateSharedHandle(h->outputTex.Get(), nullptr, GENERIC_ALL, nullptr,
                                          &h->sharedOutputHandle))) {
        h->sharedOutputHandle = nullptr;
    }
    if (FAILED(device->CreateSharedHandle(h->fence.Get(), nullptr, GENERIC_ALL, nullptr,
                                          &h->sharedFenceHandle))) {
        h->sharedFenceHandle = nullptr;
    }

    UINT numRows = 0;
    UINT64 rowBytes = 0;
    device->GetCopyableFootprints(&td, 0, 1, 0, &h->footprint, &numRows, &rowBytes, &h->totalBytes);

    D3D12_RESOURCE_DESC bd{};
    bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
    bd.Width = h->totalBytes;
    bd.Height = 1;
    bd.DepthOrArraySize = 1;
    bd.MipLevels = 1;
    bd.SampleDesc.Count = 1;
    bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;

    D3D12_HEAP_PROPERTIES uploadHeap{};
    uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
    D3D12_HEAP_PROPERTIES readbackHeap{};
    readbackHeap.Type = D3D12_HEAP_TYPE_READBACK;
    if (FAILED(device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bd,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&h->uploadBuf))) ||
        FAILED(device->CreateCommittedResource(&readbackHeap, D3D12_HEAP_FLAG_NONE, &bd,
                                               D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                               IID_PPV_ARGS(&h->readbackBuf)))) {
        return nullptr;
    }

    const std::wstring root = cfg->runtime_root ? std::wstring(cfg->runtime_root) : std::wstring();
    const uint32_t quality = cfg->quality ? cfg->quality : VFG_DML_QUALITY_HIGH;
    const uint32_t flowRes = cfg->flow_resolution ? cfg->flow_resolution : 540u;
    if (!h->backend.initialize(h->ctx, h->queue.Get(), root,
                               h->width, h->height, h->format,
                               h->multiplier, flowRes, quality)) {
        return nullptr;
    }
    return h.release();
}

VFG_DML_API int vfg_dml_push_frame(vfg_dml_handle* h,
                                   const void* pixels,
                                   uint32_t row_pitch_bytes,
                                   uint32_t parity,
                                   int reset) {
    if (!h || !pixels || !row_pitch_bytes || parity > 1) return 0;

    uint8_t* mapped = nullptr;
    D3D12_RANGE emptyRange{ 0, 0 };
    if (FAILED(h->uploadBuf->Map(0, &emptyRange, reinterpret_cast<void**>(&mapped)))) return 0;
    const uint32_t copyBytes = std::min<uint32_t>(row_pitch_bytes, h->width * 4u);
    const auto* src = static_cast<const uint8_t*>(pixels);
    for (uint32_t y = 0; y < h->height; ++y) {
        std::memcpy(mapped + static_cast<size_t>(y) * h->footprint.Footprint.RowPitch,
                    src + static_cast<size_t>(y) * row_pitch_bytes,
                    copyBytes);
    }
    h->uploadBuf->Unmap(0, nullptr);

    if (!h->resetCmdList()) return 0;
    barrier(h->list.Get(), h->inputTex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = h->uploadBuf.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    srcLoc.PlacedFootprint = h->footprint;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = h->inputTex.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    dstLoc.SubresourceIndex = 0;
    h->list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    barrier(h->list.Get(), h->inputTex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto mode = reset ? veyra::pipeline::VfgAmdDmlBackend::CaptureMode::ResetPair
                            : veyra::pipeline::VfgAmdDmlBackend::CaptureMode::ComparePair;
    const bool ok = h->backend.capture(h->list.Get(), h->inputTex.Get(), parity, mode);
    barrier(h->list.Get(), h->inputTex.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    if (!ok) return 0;
    return h->submitAndWait() ? 1 : 0;
}

VFG_DML_API int vfg_dml_generate_frame(vfg_dml_handle* h,
                                       uint32_t parity,
                                       uint32_t subframe,
                                       uint32_t multiplier,
                                       int reset,
                                       void* dst,
                                       uint32_t dst_pitch_bytes) {
    if (!h || !dst || !dst_pitch_bytes || parity > 1) return 0;
    if (!h->backend.generate(parity, subframe, multiplier, reset != 0)) return 0;

    if (!h->resetCmdList()) return 0;
    barrier(h->list.Get(), h->outputTex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const bool ok = h->backend.copyOutput(h->list.Get(), h->outputTex.Get(), parity, reset != 0);
    barrier(h->list.Get(), h->outputTex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COPY_SOURCE);
    if (!ok) return 0;

    D3D12_TEXTURE_COPY_LOCATION srcLoc{};
    srcLoc.pResource = h->outputTex.Get();
    srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    srcLoc.SubresourceIndex = 0;

    D3D12_TEXTURE_COPY_LOCATION dstLoc{};
    dstLoc.pResource = h->readbackBuf.Get();
    dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    dstLoc.PlacedFootprint = h->footprint;
    h->list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

    barrier(h->list.Get(), h->outputTex.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    if (!h->submitAndWait()) return 0;

    uint8_t* mapped = nullptr;
    D3D12_RANGE readRange{ 0, static_cast<SIZE_T>(h->totalBytes) };
    if (FAILED(h->readbackBuf->Map(0, &readRange, reinterpret_cast<void**>(&mapped)))) return 0;
    const uint32_t copyBytes = std::min<uint32_t>(dst_pitch_bytes, h->width * 4u);
    auto* out = static_cast<uint8_t*>(dst);
    for (uint32_t y = 0; y < h->height; ++y) {
        std::memcpy(out + static_cast<size_t>(y) * dst_pitch_bytes,
                    mapped + static_cast<size_t>(y) * h->footprint.Footprint.RowPitch,
                    copyBytes);
    }
    D3D12_RANGE emptyRange{ 0, 0 };
    h->readbackBuf->Unmap(0, &emptyRange);
    return 1;
}

VFG_DML_API int vfg_dml_get_shared_handles(vfg_dml_handle* h,
                                           vfg_dml_shared_handles* out) {
    if (!h || !out) return 0;
    if (!h->sharedInputHandle || !h->sharedOutputHandle || !h->sharedFenceHandle)
        return 0;
    std::memset(out, 0, sizeof(*out));
    out->input_tex_handle = h->sharedInputHandle;
    out->input_alloc_bytes = h->inputAllocBytes;
    out->output_tex_handle = h->sharedOutputHandle;
    out->output_alloc_bytes = h->outputAllocBytes;
    out->fence_handle = h->sharedFenceHandle;
    out->width = h->width;
    out->height = h->height;
    out->format = (h->format == DXGI_FORMAT_R10G10B10A2_UNORM)
                      ? VFG_DML_FMT_RGB10A2
                      : VFG_DML_FMT_RGBA8;
    return 1;
}

VFG_DML_API int vfg_dml_capture_shared(vfg_dml_handle* h,
                                       uint32_t parity,
                                       int reset,
                                       uint64_t wait_fence_value,
                                       uint64_t signal_fence_value) {
    if (!h || parity > 1 || !h->sharedInputHandle || !h->sharedFenceHandle) return 0;
    if (wait_fence_value > 0 && FAILED(h->queue->Wait(h->fence.Get(), wait_fence_value)))
        return 0;
    if (!h->resetCmdList()) return 0;
    barrier(h->list.Get(), h->inputTex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_SOURCE);
    const auto mode = reset ? veyra::pipeline::VfgAmdDmlBackend::CaptureMode::ResetPair
                            : veyra::pipeline::VfgAmdDmlBackend::CaptureMode::ComparePair;
    const bool ok = h->backend.capture(h->list.Get(), h->inputTex.Get(), parity, mode);
    barrier(h->list.Get(), h->inputTex.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
    if (!ok || FAILED(h->list->Close())) return 0;
    ID3D12CommandList* lists[] = { h->list.Get() };
    h->queue->ExecuteCommandLists(1, lists);
    if (signal_fence_value > 0 && FAILED(h->queue->Signal(h->fence.Get(), signal_fence_value)))
        return 0;
    h->lastLocalFence = signal_fence_value;
    return 1;
}

VFG_DML_API int vfg_dml_generate_shared(vfg_dml_handle* h,
                                        uint32_t parity,
                                        uint32_t subframe,
                                        uint32_t multiplier,
                                        int reset,
                                        uint64_t wait_fence_value,
                                        uint64_t signal_fence_value) {
    if (!h || parity > 1 || !h->sharedOutputHandle || !h->sharedFenceHandle) {
        veyra::log::error("c-api", "generate_shared: invalid handle/args");
        return 0;
    }
    if (wait_fence_value > 0 && FAILED(h->queue->Wait(h->fence.Get(), wait_fence_value))) {
        veyra::log::error("c-api", "generate_shared: queue->Wait failed");
        return 0;
    }
    if (!h->backend.generate(parity, subframe, multiplier, reset != 0)) {
        veyra::log::error("c-api", "generate_shared: backend.generate failed");
        return 0;
    }
    if (!h->resetCmdList()) {
        veyra::log::error("c-api", "generate_shared: resetCmdList failed");
        return 0;
    }
    barrier(h->list.Get(), h->outputTex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
    const bool ok = h->backend.copyOutput(h->list.Get(), h->outputTex.Get(), parity, reset != 0);
    barrier(h->list.Get(), h->outputTex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
    if (!ok) {
        veyra::log::error("c-api", "generate_shared: backend.copyOutput failed");
        return 0;
    }
    if (FAILED(h->list->Close())) {
        veyra::log::error("c-api", "generate_shared: list->Close failed");
        return 0;
    }
    ID3D12CommandList* lists[] = { h->list.Get() };
    h->queue->ExecuteCommandLists(1, lists);
    if (signal_fence_value > 0 && FAILED(h->queue->Signal(h->fence.Get(), signal_fence_value))) {
        veyra::log::error("c-api", "generate_shared: queue->Signal failed");
        return 0;
    }
    h->lastLocalFence = signal_fence_value;
    return 1;
}

VFG_DML_API void vfg_dml_reset(vfg_dml_handle* h) {
    if (h) {
        h->waitIdle();
        h->backend.reset();
    }
}

VFG_DML_API void vfg_dml_destroy(vfg_dml_handle* h) {
    delete h;
}

} // extern "C"
