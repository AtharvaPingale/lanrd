#include "dxgi_outputs.h"

#include <windows.h>

#include <format>

#include <dxgi.h>
#include <wrl/client.h>

namespace lanrd::host {

std::optional<OutputRect> outputDesktopRect(int outputIdx, std::wstring* error) {
    using Microsoft::WRL::ComPtr;
    auto fail = [&](std::wstring message) -> std::optional<OutputRect> {
        if (error != nullptr) {
            *error = std::move(message);
        }
        return std::nullopt;
    };
    if (outputIdx < 0) {
        return fail(L"negative output index");
    }

    ComPtr<IDXGIFactory1> factory;
    HRESULT hr = ::CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    if (FAILED(hr)) {
        return fail(
            std::format(L"CreateDXGIFactory1 failed (0x{:08X})", static_cast<unsigned>(hr)));
    }
    ComPtr<IDXGIAdapter1> adapter;
    hr = factory->EnumAdapters1(0, &adapter);
    if (FAILED(hr)) {
        return fail(std::format(L"no DXGI adapter 0 (0x{:08X})", static_cast<unsigned>(hr)));
    }
    ComPtr<IDXGIOutput> output;
    hr = adapter->EnumOutputs(static_cast<UINT>(outputIdx), &output);
    if (hr == DXGI_ERROR_NOT_FOUND) {
        return fail(
            std::format(L"adapter 0 has no output {} (is a monitor connected to it?)", outputIdx));
    }
    if (FAILED(hr)) {
        return fail(std::format(L"EnumOutputs({}) failed (0x{:08X})", outputIdx,
                                static_cast<unsigned>(hr)));
    }
    DXGI_OUTPUT_DESC desc{};
    hr = output->GetDesc(&desc);
    if (FAILED(hr)) {
        return fail(
            std::format(L"IDXGIOutput::GetDesc failed (0x{:08X})", static_cast<unsigned>(hr)));
    }
    const RECT& r = desc.DesktopCoordinates;
    return OutputRect{r.left, r.top, r.right, r.bottom};
}

}  // namespace lanrd::host
