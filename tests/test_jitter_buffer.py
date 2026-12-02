"""Unit tests for SequenceJitterBuffer: pre-buffering, reordering, wraparound, and PLC."""

import sys
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from receiver.python.jitter_buffer import SequenceJitterBuffer  # noqa: E402


class TestSequenceJitterBuffer(unittest.TestCase):
    def _make_pkt(self, seq: int, n_frames: int = 256) -> np.ndarray:
        val = float(seq % 100) / 100.0
        return np.full((n_frames, 2), val, dtype=np.float32)

    def test_prebuffer_holds_until_primed(self) -> None:
        jb = SequenceJitterBuffer(sample_rate_hz=44100, channels=2, prebuffer_ms=20.0)
        # 20 ms @ 44.1 kHz = 882 frames. Push 2 packets (512 frames) -> not primed yet.
        jb.push_packet(0, self._make_pkt(0, 256))
        jb.push_packet(1, self._make_pkt(1, 256))
        self.assertFalse(jb.is_primed())
        silence = jb.pop_frames(256)
        self.assertTrue(np.allclose(silence, 0.0))

        # Push 2 more packets (1024 frames > 882) -> primed!
        jb.push_packet(2, self._make_pkt(2, 256))
        jb.push_packet(3, self._make_pkt(3, 256))
        self.assertTrue(jb.is_primed())
        out = jb.pop_frames(256)
        self.assertTrue(np.allclose(out, 0.0))  # seq 0 had value 0.0
        out1 = jb.pop_frames(256)
        self.assertTrue(np.allclose(out1, 0.01))

    def test_reorders_out_of_order_packets(self) -> None:
        jb = SequenceJitterBuffer(sample_rate_hz=48000, channels=2, prebuffer_ms=10.0, reorder_window_packets=6)
        # Send seq 0, then 2, 3, then delayed 1
        jb.push_packet(0, np.full((256, 2), 0.1, dtype=np.float32))
        jb.push_packet(2, np.full((256, 2), 0.3, dtype=np.float32))
        jb.push_packet(3, np.full((256, 2), 0.4, dtype=np.float32))
        jb.push_packet(1, np.full((256, 2), 0.2, dtype=np.float32))

        self.assertEqual(jb.stats.packets_concealed, 0)
        self.assertEqual(jb.stats.packets_reordered, 2)
        self.assertTrue(jb.is_primed())

        for expected in (0.1, 0.2, 0.3, 0.4):
            blk = jb.pop_frames(256)
            self.assertTrue(np.allclose(blk, expected))

    def test_packet_loss_concealment_beyond_window(self) -> None:
        jb = SequenceJitterBuffer(
            sample_rate_hz=48000, channels=2, prebuffer_ms=10.0, reorder_window_packets=2, plc_mode="zero"
        )
        jb.push_packet(0, np.full((256, 2), 0.5, dtype=np.float32))
        # Skip seq 1, push seq 2, 3, 4 -> forces PLC for seq 1
        for s in (2, 3, 4):
            jb.push_packet(s, np.full((256, 2), 0.25, dtype=np.float32))

        self.assertEqual(jb.stats.packets_concealed, 1)
        self.assertTrue(np.allclose(jb.pop_frames(256), 0.5))
        self.assertTrue(np.allclose(jb.pop_frames(256), 0.0))   # PLC zero-filled for seq 1
        self.assertTrue(np.allclose(jb.pop_frames(256), 0.25))  # seq 2

    def test_32bit_sequence_wraparound(self) -> None:
        jb = SequenceJitterBuffer(sample_rate_hz=44100, channels=2, prebuffer_ms=10.0)
        seqs = [0xFFFFFFFE, 0xFFFFFFFF, 0, 1]
        for idx, s in enumerate(seqs):
            jb.push_packet(s, np.full((256, 2), 0.1 * (idx + 1), dtype=np.float32))
        self.assertEqual(jb.stats.packets_concealed, 0)
        for idx in range(4):
            blk = jb.pop_frames(256)
            self.assertTrue(np.allclose(blk, 0.1 * (idx + 1)))


if __name__ == "__main__":
    unittest.main()
