#ifndef AUDIO_BRIDGE_PROTOCOL_H
#define AUDIO_BRIDGE_PROTOCOL_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Custom Low-Latency UDP Packet Framing (Little-Endian Wire Format)
 *
 * Offset  Size  Field         Description
 * 0x00    2 B   magic         Protocol identifier (0xA55A)
 * 0x02    4 B   seq_num       Monotonic 32-bit packet counter for loss & reorder check
 * 0x06    4 B   timestamp_us  ESP32-S3 microsecond hardware timer at frame capture
 * 0x0A    2 B   payload_len   Byte length of PCM audio block (typically 1024 bytes)
 * 0x0C    N B   pcm_data      Interleaved L/R signed integer PCM samples
 */

#define AUDIO_BRIDGE_MAGIC_DATA         0xA55AU
#define AUDIO_BRIDGE_MAGIC_META         0xA55BU
#define AUDIO_BRIDGE_DEFAULT_PORT       5005U
#define AUDIO_BRIDGE_HEADER_SIZE        12U
#define AUDIO_BRIDGE_MAX_PAYLOAD_BYTES  1440U

typedef enum {
    AUDIO_PROFILE_CD_LOSSLESS     = 0,  /* 16-bit / 44.1 kHz Stereo (1.411 Mbps) */
    AUDIO_PROFILE_STUDIO_STANDARD = 1,  /* 16-bit / 48.0 kHz Stereo (1.536 Mbps) */
    AUDIO_PROFILE_HIRES_LOSSLESS  = 2,  /* 24-bit / 48.0 kHz Stereo (2.304 Mbps) */
} audio_profile_t;

typedef struct __attribute__((packed)) {
    uint16_t magic;         /* 0xA55A (little-endian) */
    uint32_t seq_num;       /* Monotonic 32-bit packet sequence number */
    uint32_t timestamp_us;  /* esp_timer_get_time() lower 32 bits at capture */
    uint16_t payload_len;   /* PCM block length in bytes (typically 1024) */
} audio_bridge_pkt_hdr_t;

_Static_assert(sizeof(audio_bridge_pkt_hdr_t) == AUDIO_BRIDGE_HEADER_SIZE,
               "audio_bridge_pkt_hdr_t must be exactly 12 bytes");

/**
 * Optional stream format announcement packet (magic = 0xA55B) sent periodically
 * or on UAC alternate interface / sample-rate changes so the PC receiver can
 * auto-configure bit depth and sample rate without breaking 0xA55A framing.
 */
typedef struct __attribute__((packed)) {
    uint16_t magic;           /* 0xA55B */
    uint32_t sample_rate_hz;  /* 44100 or 48000 */
    uint8_t  bit_depth;       /* 16 or 24 */
    uint8_t  channels;        /* 2 (Stereo) */
    uint16_t target_chunk_b;  /* Frame-aligned payload chunk size */
    uint16_t reserved;        /* 0 */
} audio_bridge_meta_pkt_t;

_Static_assert(sizeof(audio_bridge_meta_pkt_t) == 12,
               "audio_bridge_meta_pkt_t must be 12 bytes");

#ifdef __cplusplus
}
#endif

#endif /* AUDIO_BRIDGE_PROTOCOL_H */
