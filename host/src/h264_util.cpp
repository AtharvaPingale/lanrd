#include "h264_util.h"

namespace lanrd::host::h264 {

std::optional<StartCode> findStartCode(std::span<const std::uint8_t> data, std::size_t from) {
    if (data.size() < 3) {
        return std::nullopt;
    }
    for (std::size_t i = from; i + 2 < data.size(); ++i) {
        if (data[i + 2] > 1) {
            i += 2;  // None of i, i+1, i+2 can start 00 00 01.
            continue;
        }
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1) {
            // A zero before 00 00 01 makes it the 4-byte form, as long as it's at or after `from`.
            if (i > from && data[i - 1] == 0) {
                return StartCode{i - 1, 4};
            }
            return StartCode{i, 3};
        }
    }
    return std::nullopt;
}

}  // namespace lanrd::host::h264
