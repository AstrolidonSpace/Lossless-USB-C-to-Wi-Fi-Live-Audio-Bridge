"""Wire protocol definitions and PCM sample conversion for the Wi-Fi Audio Bridge."""

from __future__ import annotations

import struct
from dataclasses import dataclass
from typing import Union

import numpy as np

MAGIC_DATA = 0xA55A
MAGIC_META = 0xA55B
DEFAULT_UDP_PORT = 5005

# Offset  Size  Field         Description
# 0x00    2 B   magic         0xA55A (little-endian)
# 0x02    4 B   seq_num       Monotonic 32-bit packet counter
# 0x06    4 B   timestamp_us  ESP32-S3 hardware timer (us)
# 0x0A    2 B   payload_len   PCM block byte length
HEADER_STRUCT = struct.Struct("<HIIH")
HEADER_SIZE = HEADER_STRUCT.size  # 12 bytes

# Optional format announcement packet (magic = 0xA55B)
META_STRUCT = struct.Struct("<HIBBHH")
META_SIZE = META_STRUCT.size  # 12 bytes


@dataclass(frozen=True, slots=True)
class AudioPacket:
    seq_num: int
    timestamp_us: int
    payload_len: int
    pcm_bytes: bytes


@dataclass(frozen=True, slots=True)
class MetaPacket:
    sample_rate_hz: int
    bit_depth: int
    channels: int
    target_chunk_bytes: int


def pack_audio_packet(seq_num: int, timestamp_us: int, pcm_bytes: bytes) -> bytes:
    """Serialize a 12-byte little-endian header + PCM payload."""
    header = HEADER_STRUCT.pack(
        MAGIC_DATA,
        seq_num & 0xFFFFFFFF,
        timestamp_us & 0xFFFFFFFF,
        len(pcm_bytes) & 0xFFFF,
    )
    return header + pcm_bytes


def pack_meta_packet(
    sample_rate_hz: int,
    bit_depth: int,
    channels: int = 2,
    target_chunk_bytes: int = 1024,
) -> bytes:
    """Serialize a 12-byte format announcement packet (0xA55B)."""
    return META_STRUCT.pack(
        MAGIC_META,
        sample_rate_hz & 0xFFFFFFFF,
        bit_depth & 0xFF,
        channels & 0xFF,
        target_chunk_bytes & 0xFFFF,
        0,
    )


def unpack_packet(datagram: bytes) -> Union[AudioPacket, MetaPacket, None]:
    """Parse and validate an incoming UDP datagram. Returns None if invalid."""
    if len(datagram) < HEADER_SIZE:
        return None

    magic = struct.unpack_from("<H", datagram, 0)[0]

    if magic == MAGIC_DATA:
        _, seq_num, timestamp_us, payload_len = HEADER_STRUCT.unpack_from(datagram, 0)
        if payload_len == 0 or len(datagram) < HEADER_SIZE + payload_len:
            return None
        pcm_bytes = datagram[HEADER_SIZE : HEADER_SIZE + payload_len]
        return AudioPacket(
            seq_num=seq_num,
            timestamp_us=timestamp_us,
            payload_len=payload_len,
            pcm_bytes=pcm_bytes,
        )

    if magic == MAGIC_META and len(datagram) >= META_SIZE:
        _, sample_rate_hz, bit_depth, channels, chunk_b, _ = META_STRUCT.unpack_from(datagram, 0)
        if sample_rate_hz not in (44100, 48000) or bit_depth not in (16, 24) or channels < 1:
            return None
        return MetaPacket(
            sample_rate_hz=sample_rate_hz,
            bit_depth=bit_depth,
            channels=channels,
            target_chunk_bytes=chunk_b,
        )

    return None


def pcm_bytes_to_float32(pcm_bytes: bytes, bit_depth: int, channels: int = 2) -> np.ndarray:
    """
    Convert interleaved little-endian signed integer PCM bytes (s16le or packed s24le)
    into a float32 NumPy array of shape (n_frames, channels) normalized to [-1.0, 1.0].
    """
    bytes_per_sample = bit_depth // 8
    frame_bytes = bytes_per_sample * channels
    usable_bytes = (len(pcm_bytes) // frame_bytes) * frame_bytes
    if usable_bytes == 0:
        return np.empty((0, channels), dtype=np.float32)

    view = pcm_bytes[:usable_bytes]

    if bit_depth == 16:
        raw = np.frombuffer(view, dtype="<i2").reshape(-1, channels)
        return (raw.astype(np.float32) / 32768.0)

    if bit_depth == 24:
        raw_u8 = np.frombuffer(view, dtype=np.uint8).reshape(-1, 3)
        # Assemble little-endian 24-bit signed integers using 32-bit sign extension
        val = (
            raw_u8[:, 0].astype(np.int32)
            | (raw_u8[:, 1].astype(np.int32) << 8)
            | (raw_u8[:, 2].astype(np.int32) << 16)
        )
        val = (val << 8) >> 8  # Arithmetic sign-extension from bit 23
        return (val.astype(np.float32) / 8388608.0).reshape(-1, channels)

    raise ValueError(f"Unsupported bit depth: {bit_depth}")


def float32_to_pcm_bytes(samples: np.ndarray, bit_depth: int) -> bytes:
    """
    Convert float32 array (n_frames, channels) in [-1.0, 1.0] into packed
    little-endian signed integer PCM bytes (s16le or s24le).
    """
    clipped = np.clip(samples, -1.0, 1.0 - 1e-7)

    if bit_depth == 16:
        i16 = np.round(clipped * 32767.0).astype("<i2")
        return i16.tobytes()

    if bit_depth == 24:
        i32 = np.round(clipped * 8388607.0).astype(np.int32).reshape(-1)
        u32 = i32.view(np.uint32)
        out = np.empty((u32.shape[0], 3), dtype=np.uint8)
        out[:, 0] = u32 & 0xFF
        out[:, 1] = (u32 >> 8) & 0xFF
        out[:, 2] = (u32 >> 16) & 0xFF
        return out.tobytes()

    raise ValueError(f"Unsupported bit depth: {bit_depth}")
