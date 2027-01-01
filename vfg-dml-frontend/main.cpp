// mpv-vfg-d3d12: Minimal single-queue D3D12 frontend hosting libmpv-2.dll +
// Veyra's VfgAmdDmlBackend on the SAME ID3D12CommandQueue as the swapchain.
// Zero CUDA context, zero Vulkan, zero cross-API fence/copy overhead.
//
// Controls:
//   Space        Play / Pause
//   Left / Right Seek -5s / +5s
//   V            Toggle VFG (2x)
//   F / Alt+Ent  Toggle Fullscreen
//   Esc / Q      Quit
//
// SPDX-License-Identifier: GPL-3.0-only

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <shellapi.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <string>
#include <vector>

#include "veyra/gfx/D3D12DeviceContext.h"
#include "veyra/pipeline/VfgAmdDmlBackend.h"

using Microsoft::WRL::ComPtr;

// ---------------------------------------------------------------------------
// Minimal dynamic libmpv-2.dll ABI (no MinGW/MSVC import-lib mismatch)
// ---------------------------------------------------------------------------
struct mpv_handle;
struct mpv_render_context;

typedef enum mpv_render_param_type {
    MPV_RENDER_PARAM_INVALID        = 0,
    MPV_RENDER_PARAM_API_TYPE       = 1,
    MPV_RENDER_PARAM_SW_SIZE        = 17,
    MPV_RENDER_PARAM_SW_FORMAT      = 18,
    MPV_RENDER_PARAM_SW_STRIDE      = 19,
    MPV_RENDER_PARAM_SW_POINTER     = 20,
} mpv_render_param_type;

typedef struct mpv_render_param {
    mpv_render_param_type type;
    void *data;
} mpv_render_param;

typedef enum mpv_render_update_flag {
    MPV_RENDER_UPDATE_FRAME = 1 << 0,
} mpv_render_update_flag;

typedef void (*mpv_render_update_fn)(void *cb_ctx);

struct MpvApi {
    HMODULE dll = nullptr;
    mpv_handle *(*create)(void) = nullptr;
    int (*initialize)(mpv_handle *) = nullptr;
    void (*terminate_destroy)(mpv_handle *) = nullptr;
    int (*set_option_string)(mpv_handle *, const char *, const char *) = nullptr;
    int (*command)(mpv_handle *, const char **) = nullptr;
    int (*command_async)(mpv_handle *, uint64_t, const char **) = nullptr;
    int (*render_context_create)(mpv_render_context **, mpv_handle *, mpv_render_param *) = nullptr;
    void (*render_context_set_update_callback)(mpv_render_context *, mpv_render_update_fn, void *) = nullptr;
    uint64_t (*render_context_update)(mpv_render_context *) = nullptr;
    int (*render_context_render)(mpv_render_context *, mpv_render_param *) = nullptr;
    void (*render_context_free)(mpv_render_context *) = nullptr;

    bool load() {
        dll = LoadLibraryW(L"libmpv-2.dll");
        if (!dll) return false;
        auto bind = [this](auto &fn, const char *name) {
            fn = reinterpret_cast<std::decay_t<decltype(fn)>>(GetProcAddress(dll, name));
            return fn != nullptr;
        };
        return bind(create, "mpv_create") &&
               bind(initialize, "mpv_initialize") &&
               bind(terminate_destroy, "mpv_terminate_destroy") &&
               bind(set_option_string, "mpv_set_option_string") &&
               bind(command, "mpv_command") &&
               bind(command_async, "mpv_command_async") &&
               bind(render_context_create, "mpv_render_context_create") &&
               bind(render_context_set_update_callback, "mpv_render_context_set_update_callback") &&
               bind(render_context_update, "mpv_render_context_update") &&
               bind(render_context_render, "mpv_render_context_render") &&
               bind(render_context_free, "mpv_render_context_free");
    }
};

// ---------------------------------------------------------------------------
// App state
// ---------------------------------------------------------------------------
constexpr UINT kSwapBuffers = 2;
constexpr UINT WM_MPV_WAKEUP = WM_APP + 1;

struct App {
    HWND hwnd = nullptr;
    bool running = true;
    bool fullscreen = false;
    WINDOWPLACEMENT prevPlacement{ sizeof(WINDOWPLACEMENT) };
    bool vfgEnabled = true;

    MpvApi mpv;
    mpv_handle *ctx = nullptr;
    mpv_render_context *renderCtx = nullptr;
    std::atomic<bool> frameReady{ false };

    ComPtr<ID3D12Device> device;
    ComPtr<ID3D12CommandQueue> queue;
    ComPtr<IDXGISwapChain3> swapchain;
    ComPtr<ID3D12CommandAllocator> alloc[kSwapBuffers];
    ComPtr<ID3D12GraphicsCommandList> list;
    ComPtr<ID3D12Resource> backBuffers[kSwapBuffers];
    ComPtr<ID3D12Fence> fence;
    UINT64 fenceValues[kSwapBuffers]{};
    UINT64 nextFence = 1;
    HANDLE fenceEvent = nullptr;

    UINT width = 960;
    UINT height = 540;
    UINT pendingW = 0;
    UINT pendingH = 0;

    ComPtr<ID3D12Resource> inputTex;
    ComPtr<ID3D12Resource> outputTex;
    ComPtr<ID3D12Resource> uploadBuf;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 uploadBytes = 0;
    std::vector<uint8_t> swFrame;

    veyra::gfx::D3D12DeviceContext d3dCtx;
    veyra::pipeline::VfgAmdDmlBackend vfg;
    bool vfgReady = false;
    bool hasPair = false;
    UINT parity = 0;

    ~App() { shutdown(); }

    void waitFence(UINT64 val) {
        if (!fence || !fenceEvent || val == 0) return;
        if (fence->GetCompletedValue() >= val) return;
        if (SUCCEEDED(fence->SetEventOnCompletion(val, fenceEvent))) {
            WaitForSingleObject(fenceEvent, 5000);
        }
    }

    void waitGpuIdle() {
        if (!queue || !fence) return;
        const UINT64 val = nextFence++;
        if (SUCCEEDED(queue->Signal(fence.Get(), val))) {
            waitFence(val);
        }
    }

    static void barrier(ID3D12GraphicsCommandList *l, ID3D12Resource *r,
                        D3D12_RESOURCE_STATES before, D3D12_RESOURCE_STATES after) {
        if (before == after) return;
        D3D12_RESOURCE_BARRIER b{};
        b.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
        b.Transition = { r, D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, before, after };
        l->ResourceBarrier(1, &b);
    }

    void createFrameResources(UINT w, UINT h) {
        waitGpuIdle();
        vfg.shutdown();
        vfgReady = false;
        hasPair = false;
        parity = 0;

        inputTex.Reset();
        outputTex.Reset();
        uploadBuf.Reset();

        width = std::max(w, 64u);
        height = std::max(h, 64u);
        swFrame.assign(size_t(width) * size_t(height) * 4u, 0);

        D3D12_RESOURCE_DESC td{};
        td.Dimension = D3D12_RESOURCE_DIMENSION_TEXTURE2D;
        td.Width = width;
        td.Height = height;
        td.DepthOrArraySize = 1;
        td.MipLevels = 1;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1;

        D3D12_HEAP_PROPERTIES defaultHeap{};
        defaultHeap.Type = D3D12_HEAP_TYPE_DEFAULT;
        device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td,
                                        D3D12_RESOURCE_STATE_COMMON, nullptr,
                                        IID_PPV_ARGS(&inputTex));
        td.Flags = D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS;
        device->CreateCommittedResource(&defaultHeap, D3D12_HEAP_FLAG_NONE, &td,
                                        D3D12_RESOURCE_STATE_COMMON, nullptr,
                                        IID_PPV_ARGS(&outputTex));

        UINT numRows = 0;
        UINT64 rowBytes = 0;
        device->GetCopyableFootprints(&td, 0, 1, 0, &footprint, &numRows, &rowBytes, &uploadBytes);

        D3D12_HEAP_PROPERTIES uploadHeap{};
        uploadHeap.Type = D3D12_HEAP_TYPE_UPLOAD;
        D3D12_RESOURCE_DESC bd{};
        bd.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
        bd.Width = uploadBytes;
        bd.Height = 1;
        bd.DepthOrArraySize = 1;
        bd.MipLevels = 1;
        bd.SampleDesc.Count = 1;
        bd.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
        device->CreateCommittedResource(&uploadHeap, D3D12_HEAP_FLAG_NONE, &bd,
                                        D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                        IID_PPV_ARGS(&uploadBuf));

        if (vfgEnabled && veyra::pipeline::VfgAmdDmlBackend::mediumRuntimeAvailable(L"")) {
            vfgReady = vfg.initialize(d3dCtx, queue.Get(), L"",
                                      width, height, DXGI_FORMAT_R8G8B8A8_UNORM,
                                      2u, 540u, 1u);
            std::fprintf(stderr, "[mpv-vfg-d3d12] VFG %s (%ux%u, single D3D12 queue)\n",
                         vfgReady ? "READY" : "FAILED (passthrough)", width, height);
        }
    }

    bool initD3D12(HWND win) {
        ComPtr<IDXGIFactory6> factory;
        if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) return false;

        ComPtr<IDXGIAdapter1> chosen;
        veyra::gfx::AdapterInfo info;
        for (UINT i = 0;; ++i) {
            ComPtr<IDXGIAdapter1> a;
            if (factory->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
                                                    IID_PPV_ARGS(&a)) == DXGI_ERROR_NOT_FOUND)
                break;
            DXGI_ADAPTER_DESC1 desc{};
            if (FAILED(a->GetDesc1(&desc))) continue;
            if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
            chosen = a;
            info.description = desc.Description;
            info.vendorId = desc.VendorId;
            info.vendorIdHex = std::format("0x{:04X}", desc.VendorId);
            break;
        }
        if (!chosen) return false;
        if (FAILED(D3D12CreateDevice(chosen.Get(), D3D_FEATURE_LEVEL_12_0, IID_PPV_ARGS(&device))))
            return false;
        d3dCtx.attach(device, info);

        D3D12_COMMAND_QUEUE_DESC qd{};
        qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
        if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) return false;

        DXGI_SWAP_CHAIN_DESC1 sd{};
        sd.Width = width;
        sd.Height = height;
        sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        sd.BufferCount = kSwapBuffers;
        sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        sd.SampleDesc.Count = 1;

        ComPtr<IDXGISwapChain1> sc1;
        if (FAILED(factory->CreateSwapChainForHwnd(queue.Get(), win, &sd, nullptr, nullptr, &sc1)))
            return false;
        if (FAILED(sc1.As(&swapchain))) return false;

        for (UINT i = 0; i < kSwapBuffers; ++i) {
            if (FAILED(swapchain->GetBuffer(i, IID_PPV_ARGS(&backBuffers[i])))) return false;
            if (FAILED(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                                      IID_PPV_ARGS(&alloc[i]))))
                return false;
        }
        if (FAILED(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT,
                                             alloc[0].Get(), nullptr, IID_PPV_ARGS(&list))))
            return false;
        list->Close();
        if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence))))
            return false;
        fenceEvent = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (!fenceEvent) return false;

        createFrameResources(width, height);
        return true;
    }

    void resizeSwapchain(UINT w, UINT h) {
        if (w < 64 || h < 64) return;
        waitGpuIdle();
        for (UINT i = 0; i < kSwapBuffers; ++i) backBuffers[i].Reset();
        swapchain->ResizeBuffers(kSwapBuffers, w, h, DXGI_FORMAT_R8G8B8A8_UNORM, 0);
        for (UINT i = 0; i < kSwapBuffers; ++i) {
            swapchain->GetBuffer(i, IID_PPV_ARGS(&backBuffers[i]));
            fenceValues[i] = 0;
        }
        createFrameResources(w, h);
    }

    void uploadAndPresent(ID3D12Resource *srcTex, D3D12_RESOURCE_STATES srcState) {
        const UINT idx = swapchain->GetCurrentBackBufferIndex();
        waitFence(fenceValues[idx]);
        alloc[idx]->Reset();
        list->Reset(alloc[idx].Get(), nullptr);

        barrier(list.Get(), srcTex, srcState, D3D12_RESOURCE_STATE_COPY_SOURCE);
        barrier(list.Get(), backBuffers[idx].Get(), D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST);
        list->CopyResource(backBuffers[idx].Get(), srcTex);
        barrier(list.Get(), backBuffers[idx].Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_PRESENT);
        barrier(list.Get(), srcTex, D3D12_RESOURCE_STATE_COPY_SOURCE, srcState);

        list->Close();
        ID3D12CommandList *lists[] = { list.Get() };
        queue->ExecuteCommandLists(1, lists);
        swapchain->Present(1, 0);
        const UINT64 val = nextFence++;
        queue->Signal(fence.Get(), val);
        fenceValues[idx] = val;
    }

    void renderFrame() {
        if (pendingW && pendingH) {
            UINT w = pendingW, h = pendingH;
            pendingW = pendingH = 0;
            resizeSwapchain(w, h);
        }
        if (!renderCtx || !inputTex || !uploadBuf) return;

        int size[2] = { static_cast<int>(width), static_cast<int>(height) };
        size_t stride = size_t(width) * 4u;
        mpv_render_param params[] = {
            { MPV_RENDER_PARAM_SW_SIZE, size },
            { MPV_RENDER_PARAM_SW_FORMAT, const_cast<char *>("rgba") },
            { MPV_RENDER_PARAM_SW_STRIDE, &stride },
            { MPV_RENDER_PARAM_SW_POINTER, swFrame.data() },
            { MPV_RENDER_PARAM_INVALID, nullptr },
        };
        if (mpv.render_context_render(renderCtx, params) < 0) return;

        uint8_t *mapped = nullptr;
        D3D12_RANGE empty{ 0, 0 };
        if (SUCCEEDED(uploadBuf->Map(0, &empty, reinterpret_cast<void **>(&mapped)))) {
            for (UINT y = 0; y < height; ++y) {
                std::memcpy(mapped + size_t(y) * footprint.Footprint.RowPitch,
                            swFrame.data() + size_t(y) * stride,
                            stride);
            }
            uploadBuf->Unmap(0, nullptr);
        }

        const UINT idx = swapchain->GetCurrentBackBufferIndex();
        waitFence(fenceValues[idx]);
        alloc[idx]->Reset();
        list->Reset(alloc[idx].Get(), nullptr);

        barrier(list.Get(), inputTex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_COPY_DEST);
        D3D12_TEXTURE_COPY_LOCATION srcLoc{};
        srcLoc.pResource = uploadBuf.Get();
        srcLoc.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
        srcLoc.PlacedFootprint = footprint;
        D3D12_TEXTURE_COPY_LOCATION dstLoc{};
        dstLoc.pResource = inputTex.Get();
        dstLoc.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
        list->CopyTextureRegion(&dstLoc, 0, 0, 0, &srcLoc, nullptr);

        bool doInterp = false;
        if (vfgReady && vfgEnabled) {
            barrier(list.Get(), inputTex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COPY_SOURCE);
            const auto mode = hasPair ? veyra::pipeline::VfgAmdDmlBackend::CaptureMode::ComparePair
                                      : veyra::pipeline::VfgAmdDmlBackend::CaptureMode::ResetPair;
            vfg.capture(list.Get(), inputTex.Get(), parity, mode);
            barrier(list.Get(), inputTex.Get(), D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_COMMON);
            doInterp = hasPair;
            hasPair = true;
        } else {
            barrier(list.Get(), inputTex.Get(), D3D12_RESOURCE_STATE_COPY_DEST, D3D12_RESOURCE_STATE_COMMON);
        }
        list->Close();
        ID3D12CommandList *lists[] = { list.Get() };
        queue->ExecuteCommandLists(1, lists);
        const UINT64 val = nextFence++;
        queue->Signal(fence.Get(), val);
        fenceValues[idx] = val;

        if (doInterp && vfg.generate(parity, 1u, 2u, false)) {
            waitFence(fenceValues[idx]);
            alloc[idx]->Reset();
            list->Reset(alloc[idx].Get(), nullptr);
            barrier(list.Get(), outputTex.Get(), D3D12_RESOURCE_STATE_COMMON, D3D12_RESOURCE_STATE_UNORDERED_ACCESS);
            vfg.copyOutput(list.Get(), outputTex.Get(), parity, false);
            barrier(list.Get(), outputTex.Get(), D3D12_RESOURCE_STATE_UNORDERED_ACCESS, D3D12_RESOURCE_STATE_COMMON);
            list->Close();
            queue->ExecuteCommandLists(1, lists);
            const UINT64 gval = nextFence++;
            queue->Signal(fence.Get(), gval);
            fenceValues[idx] = gval;
            uploadAndPresent(outputTex.Get(), D3D12_RESOURCE_STATE_COMMON);
        }
        uploadAndPresent(inputTex.Get(), D3D12_RESOURCE_STATE_COMMON);
        parity ^= 1u;
    }

    static void onMpvUpdate(void *userData) {
        auto *self = static_cast<App *>(userData);
        self->frameReady.store(true, std::memory_order_release);
        if (self->hwnd) PostMessageW(self->hwnd, WM_MPV_WAKEUP, 0, 0);
    }

    bool initMpv(const std::wstring &filePath) {
        if (!mpv.load()) {
            MessageBoxW(hwnd, L"libmpv-2.dll not found next to mpv-vfg-d3d12.exe", L"Error", MB_ICONERROR);
            return false;
        }
        ctx = mpv.create();
        if (!ctx) return false;
        mpv.set_option_string(ctx, "vo", "libmpv");
        mpv.set_option_string(ctx, "hwdec", "auto");
        mpv.set_option_string(ctx, "keep-open", "yes");
        if (mpv.initialize(ctx) < 0) return false;

        mpv_render_param rparams[] = {
            { MPV_RENDER_PARAM_API_TYPE, const_cast<char *>("sw") },
            { MPV_RENDER_PARAM_INVALID, nullptr },
        };
        if (mpv.render_context_create(&renderCtx, ctx, rparams) < 0) return false;
        mpv.render_context_set_update_callback(renderCtx, onMpvUpdate, this);

        if (!filePath.empty()) loadFile(filePath);
        return true;
    }

    void loadFile(const std::wstring &filePath) {
        if (!ctx) return;
        int n = WideCharToMultiByte(CP_UTF8, 0, filePath.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (n <= 0) return;
        std::string utf8(static_cast<size_t>(n), '\0');
        WideCharToMultiByte(CP_UTF8, 0, filePath.c_str(), -1, utf8.data(), n, nullptr, nullptr);
        const char *cmd[] = { "loadfile", utf8.c_str(), nullptr };
        mpv.command_async(ctx, 0, cmd);
        hasPair = false;
    }

    void toggleFullscreen() {
        DWORD style = GetWindowLongW(hwnd, GWL_STYLE);
        if (!fullscreen) {
            MONITORINFO mi{ sizeof(mi) };
            if (GetWindowPlacement(hwnd, &prevPlacement) &&
                GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY), &mi)) {
                SetWindowLongW(hwnd, GWL_STYLE, style & ~WS_OVERLAPPEDWINDOW);
                SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                             mi.rcMonitor.right - mi.rcMonitor.left,
                             mi.rcMonitor.bottom - mi.rcMonitor.top,
                             SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
                fullscreen = true;
            }
        } else {
            SetWindowLongW(hwnd, GWL_STYLE, style | WS_OVERLAPPEDWINDOW);
            SetWindowPlacement(hwnd, &prevPlacement);
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOOWNERZORDER | SWP_FRAMECHANGED);
            fullscreen = false;
        }
    }

    void shutdown() {
        waitGpuIdle();
        vfg.shutdown();
        if (renderCtx) { mpv.render_context_free(renderCtx); renderCtx = nullptr; }
        if (ctx) { mpv.terminate_destroy(ctx); ctx = nullptr; }
        if (fenceEvent) { CloseHandle(fenceEvent); fenceEvent = nullptr; }
    }
};

static App *g_app = nullptr;

static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (!g_app) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_SIZE:
        if (wp != SIZE_MINIMIZED) {
            g_app->pendingW = LOWORD(lp);
            g_app->pendingH = HIWORD(lp);
        }
        return 0;
    case WM_DROPFILES: {
        HDROP drop = reinterpret_cast<HDROP>(wp);
        wchar_t path[MAX_PATH]{};
        if (DragQueryFileW(drop, 0, path, MAX_PATH)) g_app->loadFile(path);
        DragFinish(drop);
        return 0;
    }
    case WM_KEYDOWN: {
        switch (wp) {
        case VK_ESCAPE:
        case 'Q':
            g_app->running = false;
            PostQuitMessage(0);
            return 0;
        case VK_SPACE: {
            const char *cmd[] = { "cycle", "pause", nullptr };
            g_app->mpv.command_async(g_app->ctx, 0, cmd);
            return 0;
        }
        case VK_LEFT: {
            const char *cmd[] = { "seek", "-5", nullptr };
            g_app->mpv.command_async(g_app->ctx, 0, cmd);
            return 0;
        }
        case VK_RIGHT: {
            const char *cmd[] = { "seek", "5", nullptr };
            g_app->mpv.command_async(g_app->ctx, 0, cmd);
            return 0;
        }
        case 'V':
            g_app->vfgEnabled = !g_app->vfgEnabled;
            g_app->hasPair = false;
            std::fprintf(stderr, "[mpv-vfg-d3d12] VFG %s\n", g_app->vfgEnabled ? "ON" : "OFF");
            return 0;
        case 'F':
            g_app->toggleFullscreen();
            return 0;
        }
        break;
    }
    case WM_DESTROY:
        g_app->running = false;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int showCmd) {
    App app;
    g_app = &app;

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = L"MpvVfgD3D12";
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    RegisterClassExW(&wc);

    RECT rc{ 0, 0, static_cast<LONG>(app.width), static_cast<LONG>(app.height) };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    app.hwnd = CreateWindowExW(0, wc.lpszClassName, L"mpv-vfg-d3d12 (Single-Queue D3D12 + VFG)",
                               WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                               rc.right - rc.left, rc.bottom - rc.top,
                               nullptr, nullptr, inst, nullptr);
    if (!app.hwnd) return 1;
    DragAcceptFiles(app.hwnd, TRUE);
    ShowWindow(app.hwnd, showCmd);

    std::wstring initialFile;
    int argc = 0;
    LPWSTR *argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv && argc > 1) initialFile = argv[1];
    if (argv) LocalFree(argv);

    if (!app.initD3D12(app.hwnd)) {
        MessageBoxW(app.hwnd, L"Failed to initialize D3D12", L"Error", MB_ICONERROR);
        return 1;
    }
    if (!app.initMpv(initialFile)) return 1;

    MSG msg{};
    while (app.running) {
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (app.frameReady.exchange(false, std::memory_order_acquire)) {
            if (app.mpv.render_context_update(app.renderCtx) & MPV_RENDER_UPDATE_FRAME) {
                app.renderFrame();
            }
        } else {
            Sleep(1);
        }
    }
    app.shutdown();
    return 0;
}
