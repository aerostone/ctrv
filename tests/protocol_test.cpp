#include "ctrv/protocol.hpp"

#include <cassert>
#include <cstdint>
#include <vector>

int main() {
    const std::uint8_t check[] = {'1','2','3','4','5','6','7','8','9'};
    const auto whole_crc = ctrv::crc32(check, sizeof(check));
    assert(whole_crc == 3421780262u);
    const auto first_crc = ctrv::crc32(check, 4);
    assert(ctrv::crc32(check + 4, sizeof(check) - 4, first_crc) == whole_crc);

    ctrv::Frame sent;
    sent.type = ctrv::MessageType::Text;
    sent.event_id = 0x0102030405060708ull;
    sent.sequence = 42;
    sent.device_id[0] = 0xA5;
    sent.payload = {'A', 0, 'B', 0, 'C'};

    const auto wire = ctrv::encode_frame(sent);
    assert(!wire.empty() && wire.back() == 0);

    ctrv::StreamDecoder decoder;
    std::vector<ctrv::Frame> decoded;
    for (std::size_t i = 0; i < wire.size(); ++i) {
        auto frames = decoder.feed(&wire[i], 1);
        decoded.insert(decoded.end(), frames.begin(), frames.end());
    }
    assert(decoded.size() == 1);
    assert(decoded[0].type == sent.type);
    assert(decoded[0].event_id == sent.event_id);
    assert(decoded[0].sequence == sent.sequence);
    assert(decoded[0].device_id == sent.device_id);
    assert(decoded[0].payload == sent.payload);

    auto corrupted = wire;
    corrupted[corrupted.size() / 2] ^= 0x40;
    auto rejected = decoder.feed(corrupted.data(), corrupted.size());
    assert(rejected.empty());

    auto recovered = decoder.feed(wire.data(), wire.size());
    assert(recovered.size() == 1);
    assert(recovered[0].payload == sent.payload);

    auto too_large = sent;
    too_large.payload.resize(ctrv::kMaxPayloadSize + 1);
    assert(ctrv::encode_frame(too_large).empty());
    return 0;
}
