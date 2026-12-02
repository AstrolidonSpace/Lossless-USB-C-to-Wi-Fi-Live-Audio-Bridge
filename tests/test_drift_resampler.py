"""Unit tests for Method B AdaptiveDriftResampler under +/- 100 ppm crystal drift."""

import sys
import unittest
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from receiver.python.drift_resampler import AdaptiveDriftResampler  # noqa: E402
from receiver.python.jitter_buffer import SequenceJitterBuffer  # noqa: E402


class TestAdaptiveDriftResampler(unittest.TestCase):
    def _simulate_drift_seconds(self, drift_ppm: float, mode: str, duration_s: float = 20.0) -> tuple[float, int, int]:
        sr = 48000
        jb = SequenceJitterBuffer(sample_rate_hz=sr, channels=2, prebuffer_ms=22.0, max_buffer_ms=200.0)
        resampler = AdaptiveDriftResampler(jb, target_ms=22.0, mode=mode)

        block_frames = 240  # 5 ms per step
        n_steps = int((duration_s * sr) / block_frames)
        # Sender produces block_frames * (1 + drift_ppm / 1e6) frames per 5 ms PC callback
        sender_acc = 0.0
        seq = 0
        sample_idx = 0

        # Pre-seed 22 ms
        for _ in range(5):
            t = (np.arange(sample_idx, sample_idx + block_frames) / float(sr))
            s = np.column_stack([np.sin(2 * np.pi * 440 * t), np.sin(2 * np.pi * 440 * t)]).astype(np.float32)
            jb.push_packet(seq, s)
            seq += 1
            sample_idx += block_frames

        for _ in range(n_steps):
            sender_acc += block_frames * (1.0 + drift_ppm / 1_000_000.0)
            while sender_acc >= block_frames:
                t = (np.arange(sample_idx, sample_idx + block_frames) / float(sr))
                s = np.column_stack([np.sin(2 * np.pi * 440 * t), np.sin(2 * np.pi * 440 * t)]).astype(
                    np.float32
                )
                jb.push_packet(seq, s)
                seq += 1
                sample_idx += block_frames
                sender_acc -= block_frames

            out = resampler.pull_resampled(block_frames)
            self.assertEqual(out.shape, (block_frames, 2))
            self.assertTrue(np.all(np.isfinite(out)))

        return jb.occupancy_ms(), jb.stats.underruns, jb.stats.overruns

    def test_positive_100ppm_drift_cubic(self) -> None:
        occ_ms, underruns, overruns = self._simulate_drift_seconds(+100.0, mode="cubic", duration_s=20.0)
        self.assertEqual(underruns, 0)
        self.assertEqual(overruns, 0)
        self.assertGreater(occ_ms, 14.0)
        self.assertLess(occ_ms, 30.0)

    def test_negative_100ppm_drift_cubic(self) -> None:
        occ_ms, underruns, overruns = self._simulate_drift_seconds(-100.0, mode="cubic", duration_s=20.0)
        self.assertEqual(underruns, 0)
        self.assertEqual(overruns, 0)
        self.assertGreater(occ_ms, 14.0)
        self.assertLess(occ_ms, 30.0)

    def test_linear_and_zero_cross_modes(self) -> None:
        for mode in ("linear", "zero_cross"):
            occ_ms, underruns, overruns = self._simulate_drift_seconds(+120.0, mode=mode, duration_s=15.0)
            self.assertEqual(underruns, 0, msg=f"underruns in mode={mode}")
            self.assertEqual(overruns, 0, msg=f"overruns in mode={mode}")
            self.assertGreater(occ_ms, 12.0)
            self.assertLess(occ_ms, 32.0)


if __name__ == "__main__":
    unittest.main()
