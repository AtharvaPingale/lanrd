#pragma once

// CoordMapper (PLAN.md 6.1.7): normalized 0..65535 client coordinates -> pixels on the
// captured monitor -> SendInput's absolute 0..65535 coordinates over the virtual desktop
// (MOUSEEVENTF_VIRTUALDESK). Pure; unit-tested.

#include <cstdint>
#include <utility>

namespace lanrd::host {

struct ScreenRect {
    int left = 0;
    int top = 0;
    int width = 0;
    int height = 0;
};

// px = left + (x * (width - 1) + 32767) / 65535
constexpr int pixelFromNormalized(int left, int width, std::uint16_t v) {
    if (width <= 1) {
        return left;
    }
    return left + static_cast<int>((std::int64_t{v} * (width - 1) + 32767) / 65535);
}

// vx = ((px - vleft) * 65535 + (vwidth - 1) / 2) / (vwidth - 1)
constexpr int absoluteFromPixel(int vleft, int vwidth, int p) {
    if (vwidth <= 1) {
        return 0;
    }
    return static_cast<int>((std::int64_t{p - vleft} * 65535 + (vwidth - 1) / 2) / (vwidth - 1));
}

class CoordMapper {
public:
    CoordMapper() = default;
    CoordMapper(ScreenRect monitor, ScreenRect virtualScreen)
        : monitor_(monitor), virtual_(virtualScreen) {}

    // Normalized client coordinates -> pixel on the monitor.
    std::pair<int, int> toPixel(std::uint16_t x, std::uint16_t y) const {
        return {pixelFromNormalized(monitor_.left, monitor_.width, x),
                pixelFromNormalized(monitor_.top, monitor_.height, y)};
    }

    // Normalized client coordinates -> SendInput absolute coordinates (virtual desktop).
    std::pair<int, int> toAbsolute(std::uint16_t x, std::uint16_t y) const {
        const auto [px, py] = toPixel(x, y);
        return {absoluteFromPixel(virtual_.left, virtual_.width, px),
                absoluteFromPixel(virtual_.top, virtual_.height, py)};
    }

    const ScreenRect& monitor() const { return monitor_; }
    const ScreenRect& virtualScreen() const { return virtual_; }

private:
    ScreenRect monitor_;
    ScreenRect virtual_;
};

}  // namespace lanrd::host
