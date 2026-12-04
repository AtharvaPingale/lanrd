#pragma once

// InputInjector (PLAN.md 6.1.7): turns protocol input into SendInput calls through an
// IInputSink (SendInput in production, a recorder in tests). The conn-reader (MOUSE_BUTTON,
// KEY, TEXT, RELEASE_ALL) and input-rx (MOUSE_ABS, SCROLL) threads both call it, so every
// operation takes the mutex. Held buttons and keys are tracked so releaseAll() can let go of
// all of them on every session end (PLAN.md 7.1, P4.5).

#include <windows.h>

#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <span>
#include <string_view>
#include <vector>

#include "coord_mapper.h"

namespace lanrd::host {

struct IInputSink {
    virtual void send(std::span<INPUT> inputs) = 0;
    virtual ~IInputSink() = default;
};

// The production sink: SendInput.
class SendInputSink final : public IInputSink {
public:
    void send(std::span<INPUT> inputs) override;
};

// The SM_*VIRTUALSCREEN rectangle.
ScreenRect virtualScreenRect();

class InputInjector {
public:
    static constexpr std::size_t kMaxBatch = 256;  // INPUTs per SendInput call for TEXT.

    // `vkToScan` is MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) in production.
    InputInjector(IInputSink& sink, CoordMapper mapper,
                  std::function<std::uint16_t(std::uint16_t)> vkToScan);

    // Refresh the rectangles (display change).
    void setMapper(CoordMapper mapper);

    void moveAbs(std::uint16_t x, std::uint16_t y);
    // `b`: 1 = left, 2 = right, 3 = middle. Moves, then presses or releases, in one call.
    // False (nothing sent) for an unknown button.
    bool button(std::uint8_t b, bool down, std::uint16_t x, std::uint16_t y);
    void scroll(std::int16_t dx, std::int16_t dy);
    void key(std::uint16_t vk, std::uint16_t scan, bool down, bool extended);
    // False (nothing sent) if `utf8` isn't valid UTF-8.
    bool text(std::string_view utf8);
    // Key-up for every held key, button-up for every held button.
    void releaseAll();

    std::size_t heldKeys() const;
    std::size_t heldButtons() const;

private:
    struct HeldKey {
        std::uint16_t scan;
        bool extended;
    };

    INPUT mouseAt(std::uint16_t x, std::uint16_t y, DWORD flags) const;
    void sendLocked(std::span<INPUT> inputs);

    IInputSink& sink_;
    std::function<std::uint16_t(std::uint16_t)> vkToScan_;
    mutable std::mutex mutex_;
    CoordMapper mapper_;                     // Guarded by mutex_.
    std::bitset<3> buttons_;                 // Guarded by mutex_: left, right, middle.
    std::map<std::uint16_t, HeldKey> keys_;  // Guarded by mutex_: vk -> how it was pressed.
    std::pair<std::uint16_t, std::uint16_t> lastPos_{32768, 32768};  // Guarded by mutex_.
};

}  // namespace lanrd::host
