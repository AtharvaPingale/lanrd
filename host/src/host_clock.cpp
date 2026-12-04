#include "host_clock.h"

#include <windows.h>

namespace lanrd::host {
namespace {

std::int64_t frequency() noexcept {
    static const std::int64_t f = [] {
        LARGE_INTEGER v{};
        ::QueryPerformanceFrequency(&v);  // Never fails on Windows XP and later.
        return v.QuadPart;
    }();
    return f;
}

std::int64_t counter() noexcept {
    LARGE_INTEGER v{};
    ::QueryPerformanceCounter(&v);
    return v.QuadPart;
}

}  // namespace

std::uint64_t hostClockUs() noexcept {
    const std::int64_t f = frequency();
    const std::int64_t c = counter();
    // Split to avoid overflowing c * 1'000'000.
    return static_cast<std::uint64_t>((c / f) * 1'000'000 + (c % f) * 1'000'000 / f);
}

void busyWaitUs(std::uint32_t us) noexcept {
    if (us == 0) {
        return;
    }
    const std::int64_t end = counter() + static_cast<std::int64_t>(us) * frequency() / 1'000'000;
    while (counter() < end) {
        ::YieldProcessor();
    }
}

}  // namespace lanrd::host
