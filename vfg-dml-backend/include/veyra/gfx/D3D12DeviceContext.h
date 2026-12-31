// Minimal standalone compatibility header matching the D3D12DeviceContext surface
// used by VfgAmdDmlBackend.
#pragma once

#include <d3d12.h>
#include <wrl/client.h>

#include <cstdint>
#include <string>

namespace veyra::gfx {

struct AdapterInfo {
    std::wstring description;
    uint32_t vendorId = 0;
    std::string vendorIdHex;
};

class D3D12DeviceContext {
public:
    ID3D12Device* device() const { return device_.Get(); }
    const AdapterInfo& adapter() const { return adapter_; }

    void attach(Microsoft::WRL::ComPtr<ID3D12Device> device, AdapterInfo adapter) {
        device_ = std::move(device);
        adapter_ = std::move(adapter);
    }

private:
    Microsoft::WRL::ComPtr<ID3D12Device> device_;
    AdapterInfo adapter_;
};

} // namespace veyra::gfx
