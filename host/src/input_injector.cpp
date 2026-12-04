#include "input_injector.h"

#include <algorithm>
#include <climits>

namespace lanrd::host {
namespace {

constexpr DWORD kButtonDown[3] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN,
                                  MOUSEEVENTF_MIDDLEDOWN};
constexpr DWORD kButtonUp[3] = {MOUSEEVENTF_LEFTUP, MOUSEEVENTF_RIGHTUP, MOUSEEVENTF_MIDDLEUP};

INPUT keyInput(WORD vk, WORD scan, DWORD flags) {
    INPUT in{};
    in.type = INPUT_KEYBOARD;
    in.ki.wVk = vk;
    in.ki.wScan = scan;
    in.ki.dwFlags = flags;
    return in;
}

}  // namespace

void SendInputSink::send(std::span<INPUT> inputs) {
    if (!inputs.empty()) {
        ::SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
    }
}

ScreenRect virtualScreenRect() {
    return ScreenRect{::GetSystemMetrics(SM_XVIRTUALSCREEN), ::GetSystemMetrics(SM_YVIRTUALSCREEN),
                      ::GetSystemMetrics(SM_CXVIRTUALSCREEN),
                      ::GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}

InputInjector::InputInjector(IInputSink& sink, CoordMapper mapper,
                             std::function<std::uint16_t(std::uint16_t)> vkToScan)
    : sink_(sink), vkToScan_(std::move(vkToScan)), mapper_(mapper) {}

void InputInjector::setMapper(CoordMapper mapper) {
    std::lock_guard lock(mutex_);
    mapper_ = mapper;
}

INPUT InputInjector::mouseAt(std::uint16_t x, std::uint16_t y, DWORD flags) const {
    const auto [ax, ay] = mapper_.toAbsolute(x, y);
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = ax;
    in.mi.dy = ay;
    in.mi.dwFlags = flags | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    return in;
}

void InputInjector::sendLocked(std::span<INPUT> inputs) {
    sink_.send(inputs);
}

void InputInjector::moveAbs(std::uint16_t x, std::uint16_t y) {
    std::lock_guard lock(mutex_);
    lastPos_ = {x, y};
    INPUT in = mouseAt(x, y, MOUSEEVENTF_MOVE);
    sendLocked(std::span(&in, 1));
}

bool InputInjector::button(std::uint8_t b, bool down, std::uint16_t x, std::uint16_t y) {
    if (b < 1 || b > 3) {
        return false;
    }
    std::lock_guard lock(mutex_);
    lastPos_ = {x, y};
    // The button carries its own position: move there, then press or release, atomically.
    INPUT in[2] = {mouseAt(x, y, MOUSEEVENTF_MOVE), mouseAt(x, y, 0)};
    in[1].mi.dwFlags = (down ? kButtonDown[b - 1] : kButtonUp[b - 1]) | MOUSEEVENTF_ABSOLUTE |
                       MOUSEEVENTF_VIRTUALDESK;
    buttons_.set(b - 1u, down);
    sendLocked(in);
    return true;
}

void InputInjector::scroll(std::int16_t dx, std::int16_t dy) {
    std::lock_guard lock(mutex_);
    INPUT in[2]{};
    std::size_t n = 0;
    if (dy != 0) {
        in[n].type = INPUT_MOUSE;
        in[n].mi.dwFlags = MOUSEEVENTF_WHEEL;
        in[n].mi.mouseData = static_cast<DWORD>(static_cast<LONG>(dy));
        ++n;
    }
    if (dx != 0) {
        in[n].type = INPUT_MOUSE;
        in[n].mi.dwFlags = MOUSEEVENTF_HWHEEL;
        in[n].mi.mouseData = static_cast<DWORD>(static_cast<LONG>(dx));
        ++n;
    }
    if (n > 0) {
        sendLocked(std::span(in, n));
    }
}

void InputInjector::key(std::uint16_t vk, std::uint16_t scan, bool down, bool extended) {
    std::lock_guard lock(mutex_);
    if (scan == 0) {
        scan = vkToScan_(vk);
    }
    DWORD flags = 0;
    if (extended) {
        flags |= KEYEVENTF_EXTENDEDKEY;
    }
    if (!down) {
        flags |= KEYEVENTF_KEYUP;
    }
    INPUT in = keyInput(vk, scan, flags);
    if (down) {
        keys_[vk] = HeldKey{scan, extended};
    } else {
        keys_.erase(vk);
    }
    sendLocked(std::span(&in, 1));
}

bool InputInjector::text(std::string_view utf8) {
    if (utf8.empty()) {
        return true;
    }
    if (utf8.size() > INT_MAX) {
        return false;
    }
    const int inLen = static_cast<int>(utf8.size());
    const int n =
        ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), inLen, nullptr, 0);
    if (n <= 0) {
        return false;  // Invalid UTF-8: send nothing.
    }
    std::vector<wchar_t> units(static_cast<std::size_t>(n));
    ::MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.data(), inLen, units.data(), n);

    std::vector<INPUT> events;
    events.reserve(units.size() * 2);
    for (const wchar_t u : units) {
        if (u == L'\n') {
            events.push_back(keyInput(VK_RETURN, vkToScan_(VK_RETURN), 0));
            events.push_back(keyInput(VK_RETURN, vkToScan_(VK_RETURN), KEYEVENTF_KEYUP));
        } else {
            // Surrogate pairs are two units, each sent on its own (PLAN.md 6.1.7).
            events.push_back(keyInput(0, static_cast<WORD>(u), KEYEVENTF_UNICODE));
            events.push_back(
                keyInput(0, static_cast<WORD>(u), KEYEVENTF_UNICODE | KEYEVENTF_KEYUP));
        }
    }
    std::lock_guard lock(mutex_);
    for (std::size_t i = 0; i < events.size(); i += kMaxBatch) {
        const std::size_t len = std::min(kMaxBatch, events.size() - i);
        sendLocked(std::span(events.data() + i, len));
    }
    return true;
}

void InputInjector::releaseAll() {
    std::lock_guard lock(mutex_);
    std::vector<INPUT> events;
    for (const auto& [vk, held] : keys_) {
        events.push_back(
            keyInput(vk, held.scan, KEYEVENTF_KEYUP | (held.extended ? KEYEVENTF_EXTENDEDKEY : 0)));
    }
    for (std::size_t b = 0; b < 3; ++b) {
        if (buttons_.test(b)) {
            events.push_back(mouseAt(lastPos_.first, lastPos_.second, kButtonUp[b]));
        }
    }
    keys_.clear();
    buttons_.reset();
    if (!events.empty()) {
        sendLocked(events);
    }
}

std::size_t InputInjector::heldKeys() const {
    std::lock_guard lock(mutex_);
    return keys_.size();
}

std::size_t InputInjector::heldButtons() const {
    std::lock_guard lock(mutex_);
    return buttons_.count();
}

}  // namespace lanrd::host
