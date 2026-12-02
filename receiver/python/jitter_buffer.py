"""Sequence-ordered jitter ring buffer with Packet Loss Concealment (PLC)."""

from __future__ import annotations

import threading
from collections import deque
from dataclasses import dataclass
from typing import Dict, Optional

import numpy as np


@dataclass(slots=True)
class JitterStats:
    packets_received: int = 0
    packets_reordered: int = 0
    packets_duplicate: int = 0
    packets_late_dropped: int = 0
    packets_concealed: int = 0
    frames_written: int = 0
    frames_read: int = 0
    underruns: int = 0
    overruns: int = 0


class SequenceJitterBuffer:
    """
    Thread-safe, sequence-ordered jitter buffer holding a configurable pre-buffer
    (15-30 ms recommended) to absorb 2.4 GHz Wi-Fi airtime jitter.

    - Handles out-of-order packets via a small sequence-reorder window keyed by
      32-bit monotonic `seq_num` (wraparound-safe).
    - Commits contiguous sequences into a fast continuous float32 frame ring buffer
      so the high-priority audio output callback never blocks on dict lookups.
    - When a sequence gap exceeds the reorder window, conceals the gap with either:
        * plc_mode='repeat': crossfaded repeat of prior ~5 ms audio frame
        * plc_mode='zero':   smooth zero-amplitude fade
    """

    def __init__(
        self,
        sample_rate_hz: int = 44100,
        channels: int = 2,
        prebuffer_ms: float = 22.0,
        max_buffer_ms: float = 200.0,
        reorder_window_packets: int = 8,
        plc_mode: str = "repeat",
    ) -> None:
        self.sample_rate_hz = sample_rate_hz
        self.channels = channels
        self.prebuffer_ms = prebuffer_ms
        self.max_buffer_ms = max_buffer_ms
        self.reorder_window_packets = max(1, reorder_window_packets)
        self.plc_mode = plc_mode

        self._lock = threading.Lock()
        self._capacity_frames = max(1024, int(round((max_buffer_ms / 1000.0) * sample_rate_hz)))
        self._prebuffer_frames = max(64, int(round((prebuffer_ms / 1000.0) * sample_rate_hz)))

        self._ring = np.zeros((self._capacity_frames, channels), dtype=np.float32)
        self._write_idx = 0
        self._read_idx = 0
        self._available_frames = 0

        self._started = False
        self._primed = False
        self._expected_seq: Optional[int] = None
        self._pending: Dict[int, np.ndarray] = {}
        self._last_valid_frame_block = np.zeros(
            (max(1, int(round(0.005 * sample_rate_hz))), channels),
            dtype=np.float32,
        )
        self._typical_pkt_frames = max(64, int(round(0.0058 * sample_rate_hz)))
        self._history_latencies_ms: deque[float] = deque(maxlen=64)

        self.stats = JitterStats()

    @staticmethod
    def _seq_diff(a: int, b: int) -> int:
        """Signed 32-bit wraparound-safe difference (a - b)."""
        d = (a - b) & 0xFFFFFFFF
        if d >= 0x80000000:
            d -= 0x100000000
        return d

    def reconfigure(self, sample_rate_hz: int, channels: int) -> None:
        with self._lock:
            if sample_rate_hz == self.sample_rate_hz and channels == self.channels:
                return
            self.sample_rate_hz = sample_rate_hz
            self.channels = channels
            self._capacity_frames = max(
                1024, int(round((self.max_buffer_ms / 1000.0) * sample_rate_hz))
            )
            self._prebuffer_frames = max(
                64, int(round((self.prebuffer_ms / 1000.0) * sample_rate_hz))
            )
            self._ring = np.zeros((self._capacity_frames, channels), dtype=np.float32)
            self._last_valid_frame_block = np.zeros(
                (max(1, int(round(0.005 * sample_rate_hz))), channels),
                dtype=np.float32,
            )
            self.reset_unlocked()

    def reset_unlocked(self) -> None:
        self._write_idx = 0
        self._read_idx = 0
        self._available_frames = 0
        self._started = False
        self._primed = False
        self._expected_seq = None
        self._pending.clear()

    def reset(self) -> None:
        with self._lock:
            self.reset_unlocked()

    def _push_frames_unlocked(self, frames: np.ndarray) -> None:
        n = frames.shape[0]
        if n == 0:
            return

        if n > self._capacity_frames:
            frames = frames[-self._capacity_frames :]
            n = frames.shape[0]

        free = self._capacity_frames - self._available_frames
        if n > free:
            drop = n - free
            self._read_idx = (self._read_idx + drop) % self._capacity_frames
            self._available_frames -= drop
            self.stats.overruns += 1

        first = min(n, self._capacity_frames - self._write_idx)
        self._ring[self._write_idx : self._write_idx + first] = frames[:first]
        if n > first:
            rem = n - first
            self._ring[0:rem] = frames[first:]

        self._write_idx = (self._write_idx + n) % self._capacity_frames
        self._available_frames += n
        self.stats.frames_written += n

        if not self._primed and self._available_frames >= self._prebuffer_frames:
            self._primed = True

    def _generate_plc_frames_unlocked(self, n_frames: int) -> np.ndarray:
        if self.plc_mode == "zero":
            return np.zeros((n_frames, self.channels), dtype=np.float32)

        # Repeat prior ~5 ms frame with gentle fade-out if gap persists
        hist = self._last_valid_frame_block
        hlen = hist.shape[0]
        if hlen == 0:
            return np.zeros((n_frames, self.channels), dtype=np.float32)

        reps = (n_frames + hlen - 1) // hlen
        repeated = np.tile(hist, (reps, 1))[:n_frames].copy()
        # Apply mild exponential attenuation (1.0 -> 0.65) to avoid buzz on burst loss
        envelope = np.linspace(1.0, 0.65, n_frames, dtype=np.float32)[:, None]
        return repeated * envelope

    def push_packet(self, seq_num: int, samples: np.ndarray) -> None:
        """Insert a decoded stereo float32 packet into the sequence-ordered buffer."""
        if samples.shape[0] == 0:
            return

        with self._lock:
            self.stats.packets_received += 1
            self._typical_pkt_frames = samples.shape[0]

            if not self._started:
                self._started = True
                self._expected_seq = (seq_num + 1) & 0xFFFFFFFF
                self._push_frames_unlocked(samples)
                tail_len = min(samples.shape[0], self._last_valid_frame_block.shape[0])
                self._last_valid_frame_block[-tail_len:] = samples[-tail_len:]
                return

            assert self._expected_seq is not None
            diff = self._seq_diff(seq_num, self._expected_seq)

            if diff < 0:
                # Late or duplicate packet already passed by playback
                if diff == -1:
                    self.stats.packets_duplicate += 1
                else:
                    self.stats.packets_late_dropped += 1
                return

            if diff == 0:
                # Exact expected packet
                self._push_frames_unlocked(samples)
                tail_len = min(samples.shape[0], self._last_valid_frame_block.shape[0])
                self._last_valid_frame_block[-tail_len:] = samples[-tail_len:]
                self._expected_seq = (self._expected_seq + 1) & 0xFFFFFFFF
                self._flush_pending_unlocked()
                return

            # Future packet (out-of-order or packet loss ahead)
            if seq_num in self._pending:
                self.stats.packets_duplicate += 1
                return

            self.stats.packets_reordered += 1
            self._pending[seq_num] = samples

            # If jump is huge (e.g., sender restarted), resync cleanly
            if diff > max(64, self.reorder_window_packets * 8):
                self._pending.clear()
                self._expected_seq = (seq_num + 1) & 0xFFFFFFFF
                self._push_frames_unlocked(samples)
                return

            # Conceal gaps beyond the reorder window
            while self._pending:
                min_seq = min(
                    self._pending.keys(),
                    key=lambda s: self._seq_diff(s, self._expected_seq),  # type: ignore[arg-type]
                )
                gap = self._seq_diff(min_seq, self._expected_seq)
                if gap <= self.reorder_window_packets and len(self._pending) <= self.reorder_window_packets:
                    break
                # Advance expected_seq with PLC until we reach min_seq
                while self._expected_seq != min_seq:
                    plc = self._generate_plc_frames_unlocked(self._typical_pkt_frames)
                    self._push_frames_unlocked(plc)
                    self.stats.packets_concealed += 1
                    self._expected_seq = (self._expected_seq + 1) & 0xFFFFFFFF
                self._flush_pending_unlocked()

    def _flush_pending_unlocked(self) -> None:
        while self._expected_seq in self._pending:
            pkt = self._pending.pop(self._expected_seq)
            self._push_frames_unlocked(pkt)
            tail_len = min(pkt.shape[0], self._last_valid_frame_block.shape[0])
            self._last_valid_frame_block[-tail_len:] = pkt[-tail_len:]
            self._expected_seq = (self._expected_seq + 1) & 0xFFFFFFFF

    def pop_frames(self, n_frames: int) -> np.ndarray:
        """
        Pull `n_frames` contiguous stereo float32 frames for playback.
        If pre-buffer is not yet primed, returns silence without advancing underrun.
        If buffer underruns mid-stream, applies PLC fade to avoid clicks.
        """
        with self._lock:
            if not self._primed:
                return np.zeros((n_frames, self.channels), dtype=np.float32)

            if self._available_frames == 0:
                self.stats.underruns += 1
                self._primed = False
                return np.zeros((n_frames, self.channels), dtype=np.float32)

            take = min(n_frames, self._available_frames)
            out = np.empty((n_frames, self.channels), dtype=np.float32)

            first = min(take, self._capacity_frames - self._read_idx)
            out[:first] = self._ring[self._read_idx : self._read_idx + first]
            if take > first:
                rem = take - first
                out[first:take] = self._ring[0:rem]

            self._read_idx = (self._read_idx + take) % self._capacity_frames
            self._available_frames -= take
            self.stats.frames_read += take

            if take < n_frames:
                self.stats.underruns += 1
                missing = n_frames - take
                out[take:] = self._generate_plc_frames_unlocked(missing) * np.linspace(
                    1.0, 0.0, missing, dtype=np.float32
                )[:, None]
                self._primed = False

            return out

    def occupancy_frames(self) -> int:
        with self._lock:
            return self._available_frames

    def occupancy_ms(self) -> float:
        with self._lock:
            return (self._available_frames / float(self.sample_rate_hz)) * 1000.0

    def is_primed(self) -> bool:
        with self._lock:
            return self._primed
