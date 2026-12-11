#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace ctrv {

constexpr std::size_t kMaxPayloadSize = 64 * 1024;
constexpr std::size_t kDeviceIdSize = 16;

enum class MessageType : std::uint8_t {
    Hello = 1,
    HelloAck = 2,
    Text = 3,
    FileManifest = 4,
    FileChunk = 5,
    Ack = 6,
    Nack = 7,
    TransferDone = 8,
    Cancel = 9,
};

struct Frame {
    std::uint8_t version = 1;
    MessageType type = MessageType::Hello;
    std::uint16_t flags = 0;
    std::array<std::uint8_t, kDeviceIdSize> device_id{};
    std::uint64_t event_id = 0;
    std::uint32_t sequence = 0;
    std::vector<std::uint8_t> payload;
};

// Encodes one frame as COBS(CTRV header + payload + CRC32), terminated by 0x00.
std::vector<std::uint8_t> encode_frame(const Frame& frame);
std::uint32_t crc32(const std::uint8_t* data, std::size_t size,
                   std::uint32_t initial = 0) noexcept;

class StreamDecoder {
public:
    // Accepts arbitrary serial read chunks and returns all valid complete frames.
    // Invalid frames are discarded; a malformed frame cannot poison later input.
    std::vector<Frame> feed(const std::uint8_t* data, std::size_t size);
    void reset() noexcept;

private:
    std::vector<std::uint8_t> encoded_;
    bool discarding_ = false;
};

} // namespace ctrv
