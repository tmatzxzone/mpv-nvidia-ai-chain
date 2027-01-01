# mpv-vfg-d3d12 (Single-Queue D3D12 `libmpv` Frontend)

Minimal Windows D3D12 player that loads `libmpv-2.dll` dynamically (`MPV_RENDER_API_TYPE_SW`)
and runs Veyra's **`VfgAmdDmlBackend` (`FGX_Medium`, 2×)** on the **same `ID3D12CommandQueue`**
as the flip-model swapchain — **zero CUDA context, zero Vulkan, zero cross-API fence/copy overhead**.

## Controls
- Drag & drop a video file onto the window (or pass `mpv-vfg-d3d12.exe movie.mkv`)
- `Space` — Play / Pause
- `Left` / `Right` — Seek `-5s` / `+5s`
- `V` — Toggle VFG (2×) on / off
- `F` — Toggle Fullscreen
- `Esc` / `Q` — Quit
