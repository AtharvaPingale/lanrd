#pragma once

#include <optional>
#include <string>

namespace lanrd::host {

// An output's position on the virtual desktop, in physical pixels (DXGI DesktopCoordinates).
struct OutputRect {
    int left = 0;
    int top = 0;
    int right = 0;
    int bottom = 0;

    int width() const { return right - left; }
    int height() const { return bottom - top; }
};

// Output `outputIdx` of adapter 0, the same output ddagrab captures (PLAN.md 6.1.3, pitfall 13).
// On failure returns nullopt and, if `error` is given, a description.
std::optional<OutputRect> outputDesktopRect(int outputIdx, std::wstring* error = nullptr);

}  // namespace lanrd::host
