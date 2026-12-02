#pragma once

#include <cstdint>
#include <cstring>
#include <vector>

namespace audio_bridge {

constexpr uint16_t MAGIC_DATA = 0xA55A;
constexpr uint16_t MAGIC_META = 0xA55B;
constexpr uint16_t DEFAULT_PORT = 5005;
constexpr size_t   HEADER_SIZE = 12;

#pragma pack(push, 1)
struct AudioPacketHeader {
    uint16_t magic;
    uint32_t seq_num;
    uint32_t timestamp_us;
    uint16_t payload_len;
};

struct MetaPacket {
    uint16_t magic;
    uint32_t sample_rate_hz;
    uint8_t  bit_depth;
    uint8_t  channels;
    uint16_t target_chunk_bytes;
    uint16_t reserved;
};
#pragma pack(pop)

static_assert(sizeof(AudioPacketHeader) == HEADER_SIZE, "Header must be 12 bytes");
static_assert(sizeof(MetaPacket) == 12, "Meta packet must be 12 bytes");

inline void decode_pcm_to_float(const uint8_t* src, size_t len_bytes,
                                uint8_t bit_depth, uint8_t channels,
                                std::vector<float>& out_interleaved) {
    const size_t bytes_per_sample = bit_depth / 8;
    const size_t frame_bytes = bytes_per_sample * channels;
    if (frame_bytes == 0) {
        out_interleaved.clear();
        return;
    }
    const size_t n_frames = len_bytes / frame_bytes;
    const size_t n_samples = n_frames * channels;
    out_interleaved.resize(n_samples);

    if (bit_depth == 16) {
        for (size_t i = 0; i < n_samples; ++i) {
            int16_t s = 0;
            std::memcpy(&s, src + i * 2, 2);
            out_interleaved[i] = static_cast<float>(s) / 32768.0f;
        }
    } else if (bit_depth == 24) {
        for (size_t i = 0; i < n_samples; ++i) {
            const uint8_t* p = src + i * 3;
            int32_t v = static_cast<int32_t>(p[0]) |
                        (static_cast<int32_t>(p[1]) << 8) |
                        (static_cast<int32_t>(p[2]) << 16);
            v = (v << 8) >> 8; /* Sign-extend bit 23 */
            out_interleaved[i] = static_cast<float>(v) / 8388608.0f;
        }
    }
}

}  // namespace audio_bridge
