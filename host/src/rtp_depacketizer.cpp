#include "rtp_depacketizer.h"

#include <algorithm>
#include <cstring>

#include "lanrd/constants.h"

#include "h264_util.h"

namespace lanrd::host {
namespace {

constexpr std::uint8_t kFuStart = 0x80;
constexpr std::uint8_t kFuEnd = 0x40;
constexpr std::size_t kPrependRoom =
    2 * (h264::kStartCode.size() + RtpDepacketizer::kMaxParameterSet);

std::uint16_t be16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((p[0] << 8) | p[1]);
}

std::uint32_t be32(const std::uint8_t* p) {
    return (std::uint32_t{p[0]} << 24) | (std::uint32_t{p[1]} << 16) | (std::uint32_t{p[2]} << 8) |
           std::uint32_t{p[3]};
}

}  // namespace

std::optional<RtpPacket> parseRtpPacket(std::span<const std::uint8_t> d) {
    if (d.size() < kRtpHeaderSize || (d[0] >> 6) != 2) {
        return std::nullopt;
    }
    const bool padding = (d[0] & 0x20) != 0;
    const bool extension = (d[0] & 0x10) != 0;
    const std::size_t csrcCount = d[0] & 0x0F;

    RtpPacket p;
    p.marker = (d[1] & 0x80) != 0;
    p.payloadType = d[1] & 0x7F;
    p.seq = be16(&d[2]);
    p.timestamp = be32(&d[4]);
    p.ssrc = be32(&d[8]);

    std::size_t offset = kRtpHeaderSize + 4 * csrcCount;
    if (offset > d.size()) {
        return std::nullopt;
    }
    if (extension) {
        if (d.size() - offset < 4) {
            return std::nullopt;
        }
        const std::size_t words = be16(&d[offset + 2]);
        if (d.size() - offset - 4 < 4 * words) {
            return std::nullopt;
        }
        offset += 4 + 4 * words;
    }
    std::size_t end = d.size();
    if (padding) {
        const std::size_t count = d.back();  // Includes itself, so at least 1.
        if (count == 0 || count > end - offset) {
            return std::nullopt;
        }
        end -= count;
    }
    p.payload = d.subspan(offset, end - offset);
    return p;
}

void RtpDepacketizer::ParameterSet::set(std::span<const std::uint8_t> nal) {
    if (nal.size() <= bytes.size()) {
        std::memcpy(bytes.data(), nal.data(), nal.size());
        size = nal.size();
    }
}

RtpDepacketizer::RtpDepacketizer(Sink& sink, ParameterSetSource sdpFallback)
    : sink_(sink), sdpFallback_(std::move(sdpFallback)), buffer_(kMaxFrameBytes + kPrependRoom) {}

void RtpDepacketizer::reset() {
    haveSeq_ = false;
    expectedSeq_ = 0;
    clearAccessUnit();
    sps_.size = 0;
    pps_.size = 0;
    sdpTried_ = false;
}

void RtpDepacketizer::clearAccessUnit() {
    length_ = 0;
    active_ = false;
    corrupt_ = false;
    oversized_ = false;
    fuInProgress_ = false;
}

void RtpDepacketizer::feed(std::span<const std::uint8_t> datagram) {
    const auto packet = parseRtpPacket(datagram);
    if (!packet) {
        ++counters_.rejected;  // Treated like a lost packet: the next one shows a gap.
        return;
    }

    if (haveSeq_) {
        const auto diff = static_cast<std::int16_t>(packet->seq - expectedSeq_);
        if (diff < 0) {
            ++counters_.late;
            return;
        }
        if (diff > 0) {
            ++counters_.gaps;
            if (active_) {
                corrupt_ = true;  // Lost packets of this access unit.
            } else {
                ++counters_.lost;  // Lost between access units.
                sink_.onAccessUnitLost();
            }
        }
    }
    haveSeq_ = true;
    expectedSeq_ = static_cast<std::uint16_t>(packet->seq + 1);

    if (active_ && packet->timestamp != timestamp_) {
        finalize();  // A new timestamp starts a new access unit, marker or not.
    }
    if (!active_) {
        active_ = true;
        timestamp_ = packet->timestamp;
    }

    handlePayload(packet->payload);

    if (packet->marker) {
        finalize();
    }
}

void RtpDepacketizer::append(std::span<const std::uint8_t> bytes) {
    if (oversized_) {
        return;
    }
    if (bytes.size() > kMaxFrameBytes - length_) {
        oversized_ = true;
        return;
    }
    if (!bytes.empty()) {
        std::memcpy(buffer_.data() + length_, bytes.data(), bytes.size());
        length_ += bytes.size();
    }
}

void RtpDepacketizer::appendNal(std::uint8_t header, std::span<const std::uint8_t> rest) {
    append(h264::kStartCode);
    append(std::span(&header, 1));
    append(rest);
}

void RtpDepacketizer::handlePayload(std::span<const std::uint8_t> payload) {
    if (payload.empty()) {
        corrupt_ = true;
        return;
    }
    const std::uint8_t type = h264::nalType(payload[0]);
    if (type >= 1 && type <= 23) {
        if (fuInProgress_) {
            corrupt_ = true;  // The fragmented NAL before this one never ended.
            fuInProgress_ = false;
        }
        appendNal(payload[0], payload.subspan(1));
    } else if (type == h264::kNalStapA) {
        if (fuInProgress_) {
            corrupt_ = true;
            fuInProgress_ = false;
        }
        std::size_t pos = 1;
        if (pos == payload.size()) {
            corrupt_ = true;  // An aggregation packet with nothing in it.
        }
        while (pos < payload.size()) {
            if (payload.size() - pos < 2) {
                corrupt_ = true;
                break;
            }
            const std::size_t size = be16(&payload[pos]);
            pos += 2;
            if (size == 0 || size > payload.size() - pos) {
                corrupt_ = true;
                break;
            }
            appendNal(payload[pos], payload.subspan(pos + 1, size - 1));
            pos += size;
        }
    } else if (type == h264::kNalFuA) {
        if (payload.size() < 2) {
            corrupt_ = true;
            return;
        }
        const std::uint8_t indicator = payload[0];
        const std::uint8_t fuHeader = payload[1];
        const auto data = payload.subspan(2);
        if (fuHeader & kFuStart) {
            if (fuInProgress_) {
                corrupt_ = true;  // The previous fragmented NAL never ended.
            }
            const auto header = static_cast<std::uint8_t>((indicator & 0xE0) | (fuHeader & 0x1F));
            appendNal(header, data);
            fuInProgress_ = (fuHeader & kFuEnd) == 0;
        } else if (!fuInProgress_) {
            corrupt_ = true;  // A continuation whose start we never saw.
        } else {
            append(data);
            if (fuHeader & kFuEnd) {
                fuInProgress_ = false;
            }
        }
    } else {
        ++counters_.unsupportedNal;
        corrupt_ = true;
    }
}

void RtpDepacketizer::cacheParameterSets(std::span<const std::uint8_t> annexB, bool& hasIdr,
                                         bool& hasSps, bool& hasPps) {
    h264::forEachNal(annexB, [&](std::span<const std::uint8_t> nal) {
        switch (h264::nalType(nal[0])) {
            case h264::kNalIdr:
                hasIdr = true;
                break;
            case h264::kNalSps:
                hasSps = true;
                sps_.set(nal);
                break;
            case h264::kNalPps:
                hasPps = true;
                pps_.set(nal);
                break;
            default:
                break;
        }
    });
}

void RtpDepacketizer::seedFromSdp() {
    if (sdpTried_ || !sdpFallback_) {
        return;
    }
    sdpTried_ = true;
    for (const auto& nal : sdpFallback_()) {
        if (nal.empty()) {
            continue;
        }
        const std::uint8_t type = h264::nalType(nal[0]);
        if (type == h264::kNalSps && sps_.size == 0) {
            sps_.set(nal);
        } else if (type == h264::kNalPps && pps_.size == 0) {
            pps_.set(nal);
        }
    }
}

void RtpDepacketizer::finalize() {
    if (!active_) {
        return;
    }
    if (fuInProgress_) {
        corrupt_ = true;  // The last fragmented NAL never ended.
    }
    if (corrupt_ || oversized_) {
        if (oversized_) {
            ++counters_.oversized;
        }
        ++counters_.lost;
        clearAccessUnit();
        sink_.onAccessUnitLost();
        return;
    }
    if (length_ == 0) {
        clearAccessUnit();
        return;
    }

    bool hasIdr = false;
    bool hasSps = false;
    bool hasPps = false;
    cacheParameterSets(std::span(buffer_.data(), length_), hasIdr, hasSps, hasPps);

    if (hasIdr && (!hasSps || !hasPps)) {
        if ((!hasSps && sps_.size == 0) || (!hasPps && pps_.size == 0)) {
            seedFromSdp();
        }
        // Prepend whatever is missing and known, SPS before PPS.
        const std::size_t spsBytes = !hasSps && sps_.size ? h264::kStartCode.size() + sps_.size : 0;
        const std::size_t ppsBytes = !hasPps && pps_.size ? h264::kStartCode.size() + pps_.size : 0;
        const std::size_t extra = spsBytes + ppsBytes;
        if (extra > kMaxFrameBytes - length_) {
            ++counters_.oversized;
            ++counters_.lost;
            clearAccessUnit();
            sink_.onAccessUnitLost();
            return;
        }
        if (extra > 0) {
            std::memmove(buffer_.data() + extra, buffer_.data(), length_);
            std::uint8_t* out = buffer_.data();
            if (spsBytes) {
                std::memcpy(out, h264::kStartCode.data(), h264::kStartCode.size());
                std::memcpy(out + h264::kStartCode.size(), sps_.bytes.data(), sps_.size);
                out += spsBytes;
            }
            if (ppsBytes) {
                std::memcpy(out, h264::kStartCode.data(), h264::kStartCode.size());
                std::memcpy(out + h264::kStartCode.size(), pps_.bytes.data(), pps_.size);
            }
            length_ += extra;
        }
        if ((!hasSps && spsBytes == 0) || (!hasPps && ppsBytes == 0)) {
            ++counters_.missingParameterSets;
        }
    }

    ++counters_.accessUnits;
    const std::size_t length = length_;
    clearAccessUnit();
    sink_.onAccessUnit(std::span(buffer_.data(), length), hasIdr);
}

}  // namespace lanrd::host
