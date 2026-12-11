#include "ctrv/protocol.hpp"

#include <algorithm>
#include <limits>

namespace ctrv {
namespace {

constexpr std::uint8_t kMagic[] = {'C', 'T', 'R', 'V'};
constexpr std::size_t kHeaderSize = 4 + 1 + 1 + 2 + kDeviceIdSize + 8 + 4 + 4;
constexpr std::size_t kCrcSize = 4;
constexpr std::size_t kMaxRawSize = kHeaderSize + kMaxPayloadSize + kCrcSize;
constexpr std::size_t kMaxEncodedSize = kMaxRawSize + (kMaxRawSize / 254) + 2;

void append_u16(std::vector<std::uint8_t>& out, std::uint16_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void append_u32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

void append_u64(std::vector<std::uint8_t>& out, std::uint64_t value) {
    for (int shift = 56; shift >= 0; shift -= 8) {
        out.push_back(static_cast<std::uint8_t>(value >> shift));
    }
}

std::uint16_t read_u16(const std::uint8_t* p) {
    return static_cast<std::uint16_t>((static_cast<std::uint16_t>(p[0]) << 8) | p[1]);
}

std::uint32_t read_u32(const std::uint8_t* p) {
    return (static_cast<std::uint32_t>(p[0]) << 24) |
           (static_cast<std::uint32_t>(p[1]) << 16) |
           (static_cast<std::uint32_t>(p[2]) << 8) |
           static_cast<std::uint32_t>(p[3]);
}

std::uint64_t read_u64(const std::uint8_t* p) {
    std::uint64_t value = 0;
    for (std::size_t i = 0; i < 8; ++i) value = (value << 8) | p[i];
    return value;
}

std::uint32_t crc32_impl(const std::uint8_t* data, std::size_t size, std::uint32_t initial) noexcept {
    std::uint32_t crc = initial ^ 0xFFFFFFFFu;
    for (std::size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit) {
            const std::uint32_t mask = 0u - (crc & 1u);
            crc = (crc >> 1) ^ (3988292384u & mask);
        }
    }
    return ~crc;
}

std::vector<std::uint8_t> cobs_encode(const std::vector<std::uint8_t>& input) {
    std::vector<std::uint8_t> output;
    output.reserve(input.size() + input.size() / 254 + 1);
    std::size_t code_index = 0;
    output.push_back(0);
    std::uint8_t code = 1;

    for (const auto byte : input) {
        if (byte == 0) {
            output[code_index] = code;
            code_index = output.size();
            output.push_back(0);
            code = 1;
        } else {
            output.push_back(byte);
            if (++code == 0xFF) {
                output[code_index] = code;
                code_index = output.size();
                output.push_back(0);
                code = 1;
            }
        }
    }

    output[code_index] = code;
    return output;
}

bool cobs_decode(const std::vector<std::uint8_t>& input, std::vector<std::uint8_t>& output) {
    output.clear();
    output.reserve(input.size());
    std::size_t i = 0;
    while (i < input.size()) {
        const std::uint8_t code = input[i++];
        if (code == 0) return false;
        const std::size_t count = static_cast<std::size_t>(code) - 1;
        if (count > input.size() - i) return false;
        output.insert(output.end(), input.begin() + static_cast<std::ptrdiff_t>(i),
                      input.begin() + static_cast<std::ptrdiff_t>(i + count));
        i += count;
        if (code != 0xFF && i < input.size()) output.push_back(0);
    }
    return true;
}

bool decode_frame(const std::vector<std::uint8_t>& encoded, Frame& frame) {
    std::vector<std::uint8_t> raw;
    if (!cobs_decode(encoded, raw) || raw.size() < kHeaderSize + kCrcSize) return false;
    if (!std::equal(std::begin(kMagic), std::end(kMagic), raw.begin())) return false;
    if (raw.size() > kMaxRawSize) return false;

    const std::uint32_t payload_size = read_u32(raw.data() + 36);
    if (payload_size > kMaxPayloadSize || raw.size() != kHeaderSize + payload_size + kCrcSize) return false;
    const std::uint32_t expected_crc = read_u32(raw.data() + raw.size() - kCrcSize);
    if (crc32_impl(raw.data(), raw.size() - kCrcSize, 0) != expected_crc) return false;

    const auto type = raw[5];
    if (type < static_cast<std::uint8_t>(MessageType::Hello) ||
        type > static_cast<std::uint8_t>(MessageType::Cancel)) return false;

    if (raw[4] != 1) return false;
    frame.version = raw[4];
    frame.type = static_cast<MessageType>(type);
    frame.flags = read_u16(raw.data() + 6);
    std::copy_n(raw.data() + 8, kDeviceIdSize, frame.device_id.begin());
    frame.event_id = read_u64(raw.data() + 24);
    frame.sequence = read_u32(raw.data() + 32);
    frame.payload.assign(raw.begin() + static_cast<std::ptrdiff_t>(kHeaderSize),
                         raw.end() - static_cast<std::ptrdiff_t>(kCrcSize));
    return true;
}

} // namespace

std::uint32_t crc32(const std::uint8_t* data, std::size_t size, std::uint32_t initial) noexcept {
    return crc32_impl(data, size, initial);
}

std::vector<std::uint8_t> encode_frame(const Frame& frame) {
    if (frame.payload.size() > kMaxPayloadSize ||
        frame.payload.size() > std::numeric_limits<std::uint32_t>::max()) return {};

    std::vector<std::uint8_t> raw;
    raw.reserve(kHeaderSize + frame.payload.size() + kCrcSize);
    raw.insert(raw.end(), std::begin(kMagic), std::end(kMagic));
    raw.push_back(frame.version);
    raw.push_back(static_cast<std::uint8_t>(frame.type));
    append_u16(raw, frame.flags);
    raw.insert(raw.end(), frame.device_id.begin(), frame.device_id.end());
    append_u64(raw, frame.event_id);
    append_u32(raw, frame.sequence);
    append_u32(raw, static_cast<std::uint32_t>(frame.payload.size()));
    raw.insert(raw.end(), frame.payload.begin(), frame.payload.end());
    append_u32(raw, crc32(raw.data(), raw.size()));

    auto encoded = cobs_encode(raw);
    encoded.push_back(0);
    return encoded;
}

std::vector<Frame> StreamDecoder::feed(const std::uint8_t* data, std::size_t size) {
    std::vector<Frame> frames;
    if (!data && size != 0) return frames;
    for (std::size_t i = 0; i < size; ++i) {
        const auto byte = data[i];
        if (byte == 0) {
            if (!discarding_ && !encoded_.empty()) {
                Frame frame;
                if (decode_frame(encoded_, frame)) frames.push_back(std::move(frame));
            }
            encoded_.clear();
            discarding_ = false;
            continue;
        }

        if (discarding_) continue;
        if (encoded_.size() >= kMaxEncodedSize) {
            encoded_.clear();
            discarding_ = true;
        } else {
            encoded_.push_back(byte);
        }
    }
    return frames;
}

void StreamDecoder::reset() noexcept {
    encoded_.clear();
    discarding_ = false;
}

} // namespace ctrv
