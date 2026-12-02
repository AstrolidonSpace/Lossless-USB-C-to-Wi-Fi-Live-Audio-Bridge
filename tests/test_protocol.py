"""Unit tests for the 12-byte 0xA55A binary UDP protocol and PCM codecs."""

import struct
import sys
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from receiver.python.protocol import (  # noqa: E402
    HEADER_SIZE,
    MAGIC_DATA,
    AudioPacket,
    MetaPacket,
    float32_to_pcm_bytes,
    pack_audio_packet,
    pack_meta_packet,
    pcm_bytes_to_float32,
    unpack_packet,
)


class TestAudioBridgeProtocol(unittest.TestCase):
    def test_header_layout_offsets_and_endianness(self) -> None:
        self.assertEqual(HEADER_SIZE, 12)
        pcm = b"\x01\x02\x03\x04" * 256  # 1024 bytes
        pkt_bytes = pack_audio_packet(seq_num=0x11223344, timestamp_us=0xAABBCCDD, pcm_bytes=pcm)
        self.assertEqual(len(pkt_bytes), 12 + 1024)

        magic, seq, ts, plen = struct.unpack_from("<HIIH", pkt_bytes, 0)
        self.assertEqual(magic, MAGIC_DATA)
        self.assertEqual(seq, 0x11223344)
        self.assertEqual(ts, 0xAABBCCDD)
        self.assertEqual(plen, 1024)

        parsed = unpack_packet(pkt_bytes)
        self.assertIsInstance(parsed, AudioPacket)
        assert isinstance(parsed, AudioPacket)
        self.assertEqual(parsed.seq_num, 0x11223344)
        self.assertEqual(parsed.timestamp_us, 0xAABBCCDD)
        self.assertEqual(parsed.payload_len, 1024)
        self.assertEqual(parsed.pcm_bytes, pcm)

    def test_meta_packet_roundtrip(self) -> None:
        raw = pack_meta_packet(sample_rate_hz=48000, bit_depth=24, channels=2, target_chunk_bytes=1020)
        self.assertEqual(len(raw), 12)
        parsed = unpack_packet(raw)
        self.assertIsInstance(parsed, MetaPacket)
        assert isinstance(parsed, MetaPacket)
        self.assertEqual(parsed.sample_rate_hz, 48000)
        self.assertEqual(parsed.bit_depth, 24)
        self.assertEqual(parsed.channels, 2)
        self.assertEqual(parsed.target_chunk_bytes, 1020)

    def test_invalid_packets_rejected(self) -> None:
        self.assertIsNone(unpack_packet(b"\x00" * 5))
        bad_magic = struct.pack("<HIIH", 0xBEEF, 1, 2, 4) + b"\x00\x00\x00\x00"
        self.assertIsNone(unpack_packet(bad_magic))
        truncated = struct.pack("<HIIH", MAGIC_DATA, 1, 2, 1024) + b"\x00" * 16
        self.assertIsNone(unpack_packet(truncated))

    def test_pcm_16bit_roundtrip(self) -> None:
        t = np.linspace(0, 1, 256, endpoint=False)
        src = np.column_stack([0.8 * np.sin(2 * np.pi * 5 * t), -0.6 * np.cos(2 * np.pi * 3 * t)]).astype(
            np.float32
        )
        raw = float32_to_pcm_bytes(src, bit_depth=16)
        self.assertEqual(len(raw), 256 * 2 * 2)
        decoded = pcm_bytes_to_float32(raw, bit_depth=16, channels=2)
        self.assertEqual(decoded.shape, (256, 2))
        self.assertLess(np.max(np.abs(decoded - src)), 1e-4)

    def test_pcm_24bit_packed_roundtrip_and_sign_extension(self) -> None:
        src = np.array(
            [
                [0.0, -0.5],
                [0.75, -0.999],
                [-1e-5, 1e-5],
            ],
            dtype=np.float32,
        )
        raw = float32_to_pcm_bytes(src, bit_depth=24)
        self.assertEqual(len(raw), 3 * 2 * 3)  # 3 frames * 2 ch * 3 bytes = 18 B
        decoded = pcm_bytes_to_float32(raw, bit_depth=24, channels=2)
        self.assertEqual(decoded.shape, (3, 2))
        self.assertLess(np.max(np.abs(decoded - src)), 1e-6)


if __name__ == "__main__":
    unittest.main()
