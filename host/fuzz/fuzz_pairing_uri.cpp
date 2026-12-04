// fuzz_pairing_uri: the pairing URI parser (PLAN.md 5.6), which reads text pasted or scanned by
// the user. Anything it accepts must survive a round trip: makeUri of the result parses back to
// the same values, and a URI already in canonical form (parameters in the order h, p, id, k)
// is reproduced byte for byte. base64UrlDecode results must re-encode to the input.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

#include "lanrd/pairing_uri.h"

#include "fuzz_check.h"

extern "C" int LLVMFuzzerTestOneInput(const std::uint8_t* data, std::size_t size) {
    const std::string_view text(reinterpret_cast<const char*>(data), size);

    if (const auto parsed = lanrd::pairing::parseUri(text)) {
        const std::string canonical = lanrd::pairing::makeUri(*parsed);
        const auto again = lanrd::pairing::parseUri(canonical);
        LANRD_FUZZ_CHECK(again && *again == *parsed);
        if (text.find("&p=") < text.find("&id=") && text.find("&id=") < text.find("&t=") &&
            text.starts_with("lanrd://pair?h=")) {
            LANRD_FUZZ_CHECK(text == canonical);
        }
    }

    // A "lanrd://pair?" prefix helps the fuzzer reach the parameter parser quickly.
    const std::string prefixed = "lanrd://pair?" + std::string(text);
    if (const auto parsed = lanrd::pairing::parseUri(prefixed)) {
        LANRD_FUZZ_CHECK(lanrd::pairing::parseUri(lanrd::pairing::makeUri(*parsed)) == parsed);
    }

    if (const auto bytes = lanrd::pairing::base64UrlDecode(text)) {
        LANRD_FUZZ_CHECK(lanrd::pairing::base64UrlEncode(*bytes) == text);
    }
    if (const auto ip = lanrd::pairing::parseIpv4(text)) {
        LANRD_FUZZ_CHECK(lanrd::pairing::formatIpv4(*ip) == text);
    }
    return 0;
}
