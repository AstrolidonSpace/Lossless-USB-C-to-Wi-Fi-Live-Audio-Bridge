"""Method B — Adaptive Receiver Resampling (PC-Level Drift Compensation)."""

from __future__ import annotations

from dataclasses import dataclass

import numpy as np

from .jitter_buffer import SequenceJitterBuffer


@dataclass(slots=True)
class DriftTelemetry:
    ema_depth_ms: float = 0.0
    target_ms: float = 22.0
    rate_ratio: float = 1.0
    drift_ppm: float = 0.0
    zero_cross_adjustments: int = 0


class AdaptiveDriftResampler:
    """
    Tracks moving-average jitter buffer occupancy (targeting ~20-30 ms) and
    compensates crystal oscillator variance (typically +/- 50-100 ppm between
    smartphone USB host clock and PC DAC clock).

    Modes:
      - 'cubic':      4-point Catmull-Rom cubic interpolator (default, transparent)
      - 'linear':     Lightweight 2-point linear interpolator
      - 'zero_cross': Single zero-crossing sample drop/duplicate when error exceeds threshold
    """

    def __init__(
        self,
        jitter_buffer: SequenceJitterBuffer,
        target_ms: float = 22.0,
        mode: str = "cubic",
        kp: float = 0.00018,
        ki: float = 0.000015,
        max_ppm: float = 3000.0,
    ) -> None:
        if mode not in ("cubic", "linear", "zero_cross"):
            raise ValueError(f"Unsupported resampler mode: {mode}")

        self.jb = jitter_buffer
        self.target_ms = target_ms
        self.mode = mode
        self.kp = kp
        self.ki = ki
        self.max_ratio_delta = max_ppm / 1_000_000.0

        self._ema_depth_ms = target_ms
        self._integral_err = 0.0
        self._rate_ratio = 1.0
        self._phase = 0.0  # Fractional input frame offset in [0, 1)

        # Continuous history across callback invocations for click-free interpolation
        self._input_buf = np.zeros((4, jitter_buffer.channels), dtype=np.float32)
        self._zero_cross_adj = 0

    def reset(self) -> None:
        self._ema_depth_ms = self.target_ms
        self._integral_err = 0.0
        self._rate_ratio = 1.0
        self._phase = 0.0
        self._input_buf = np.zeros((4, self.jb.channels), dtype=np.float32)

    def _update_controller(self) -> float:
        if not self.jb.is_primed():
            self._rate_ratio = 1.0
            return 1.0

        depth_ms = self.jb.occupancy_ms()
        # Exponential moving average (~0.5 s time constant at 5-10 ms callbacks)
        alpha = 0.04
        self._ema_depth_ms = (1.0 - alpha) * self._ema_depth_ms + alpha * depth_ms

        # Positive error => buffer deeper than target => consume slightly faster (> 1.0)
        err_ms = self._ema_depth_ms - self.target_ms
        self._integral_err = float(np.clip(self._integral_err + err_ms, -500.0, 500.0))

        delta = (self.kp * err_ms) + (self.ki * self._integral_err)
        delta = float(np.clip(delta, -self.max_ratio_delta, self.max_ratio_delta))
        self._rate_ratio = 1.0 + delta
        return self._rate_ratio

    def pull_resampled(self, output_frames: int) -> np.ndarray:
        """
        Produce `output_frames` stereo float32 frames smoothly resampled from the
        jitter buffer to hold latency near `target_ms` indefinitely.
        """
        channels = self.jb.channels
        if self._input_buf.shape[1] != channels:
            self._input_buf = np.zeros((4, channels), dtype=np.float32)

        if not self.jb.is_primed():
            return self.jb.pop_frames(output_frames)

        ratio = self._update_controller()

        if self.mode == "zero_cross":
            return self._pull_zero_crossing(output_frames, ratio)

        # Number of new input frames needed to advance `output_frames` at `ratio`
        positions = self._phase + np.arange(output_frames, dtype=np.float64) * ratio
        last_pos = float(positions[-1]) if output_frames > 0 else self._phase
        next_phase_total = self._phase + output_frames * ratio
        int_consume = int(np.floor(next_phase_total))
        self._phase = next_phase_total - int_consume

        # Ensure we have enough samples buffered for index `floor(last_pos) + 2` (cubic lookahead)
        needed_total = max(int_consume + 4, int(np.floor(last_pos)) + 4)
        have = self._input_buf.shape[0]
        if have < needed_total:
            pull_n = needed_total - have
            fresh = self.jb.pop_frames(pull_n)
            self._input_buf = np.vstack([self._input_buf, fresh])

        idx0 = np.floor(positions).astype(np.int64)
        frac = (positions - idx0).astype(np.float32)[:, None]

        # Cubic requires idx0 - 1 >= 0; pad base offset by +1
        base = idx0 + 1
        if base[-1] + 2 >= self._input_buf.shape[0]:
            extra = (base[-1] + 3) - self._input_buf.shape[0]
            self._input_buf = np.vstack([self._input_buf, self.jb.pop_frames(int(extra))])

        if self.mode == "linear":
            y0 = self._input_buf[base]
            y1 = self._input_buf[base + 1]
            out = y0 + frac * (y1 - y0)
        else:
            # 4-point Catmull-Rom cubic Hermite interpolation
            ym1 = self._input_buf[base - 1]
            y0 = self._input_buf[base]
            y1 = self._input_buf[base + 1]
            y2 = self._input_buf[base + 2]

            t = frac
            t2 = t * t
            t3 = t2 * t
            out = 0.5 * (
                (2.0 * y0)
                + (-ym1 + y1) * t
                + (2.0 * ym1 - 5.0 * y0 + 4.0 * y1 - y2) * t2
                + (-ym1 + 3.0 * y0 - 3.0 * y1 + y2) * t3
            )

        # Slide input buffer forward by `int_consume`, preserving lookback history
        if int_consume > 0:
            keep_from = min(int_consume, max(0, self._input_buf.shape[0] - 4))
            self._input_buf = self._input_buf[keep_from:]

        return out.astype(np.float32, copy=False)

    def _pull_zero_crossing(self, output_frames: int, ratio: float) -> np.ndarray:
        """Drop or duplicate a single zero-crossing frame when drift exceeds +/- 3 ms."""
        err_ms = self._ema_depth_ms - self.target_ms
        if err_ms > 3.0:
            # Pull 1 extra frame and drop the quietest/zero-crossing frame
            raw = self.jb.pop_frames(output_frames + 1)
            mono = np.abs(raw[:, 0]) + np.abs(raw[:, -1])
            zc_idx = int(np.argmin(mono))
            self._zero_cross_adj += 1
            return np.delete(raw, zc_idx, axis=0)

        if err_ms < -3.0 and output_frames > 1:
            # Pull 1 fewer frame and duplicate the quietest/zero-crossing frame
            raw = self.jb.pop_frames(output_frames - 1)
            mono = np.abs(raw[:, 0]) + np.abs(raw[:, -1])
            zc_idx = int(np.argmin(mono))
            self._zero_cross_adj += 1
            return np.insert(raw, zc_idx, raw[zc_idx], axis=0)

        return self.jb.pop_frames(output_frames)

    def telemetry(self) -> DriftTelemetry:
        return DriftTelemetry(
            ema_depth_ms=self._ema_depth_ms,
            target_ms=self.target_ms,
            rate_ratio=self._rate_ratio,
            drift_ppm=(self._rate_ratio - 1.0) * 1_000_000.0,
            zero_cross_adjustments=self._zero_cross_adj,
        )
