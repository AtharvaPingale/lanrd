#pragma once

#include <string>
#include <string_view>

namespace lanrd {

// UTF-16 to UTF-8. Unpaired surrogates become U+FFFD.
std::string toUtf8(std::wstring_view text);

// UTF-8 to UTF-16. Throws std::invalid_argument if the input isn't valid UTF-8.
std::wstring fromUtf8(std::string_view text);

}  // namespace lanrd
