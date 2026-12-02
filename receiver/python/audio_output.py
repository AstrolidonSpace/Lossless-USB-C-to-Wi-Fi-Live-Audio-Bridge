"""Audio output backends: sounddevice (WASAPI/PortAudio), WAV capture, and null sink."""

from __future__ import annotations

import wave
from typing import Callable, Optional

import numpy as np

from .protocol import float32_to_pcm_bytes


class AudioOutputBase:
    def start(self) -> None:
        raise NotImplementedError

    def stop(self) -> None:
        raise NotImplementedError

    def reconfigure(self, sample_rate_hz: int, channels: int) -> None:
        raise NotImplementedError


class SoundDeviceOutput(AudioOutputBase):
    """High-priority OS audio callback output via sounddevice (PortAudio/WASAPI)."""

    def __init__(
        self,
        pull_callback: Callable[[int], np.ndarray],
        sample_rate_hz: int = 44100,
        channels: int = 2,
        blocksize: int = 256,
        device: Optional[int | str] = None,
    ) -> None:
        try:
            import sounddevice as sd
        except ImportError as exc:
            raise RuntimeError(
                "sounddevice is not installed. Run `pip install -r receiver/python/requirements.txt` "
                "or pass `--sink null` / `--sink wav`."
            ) from exc

        self._sd = sd
        self._pull_callback = pull_callback
        self.sample_rate_hz = sample_rate_hz
        self.channels = channels
        self.blocksize = blocksize
        self.device = device
        self._device_rate = sample_rate_hz
        self._src_phase = 0.0
        self._hist = np.zeros((0, channels), dtype=np.float32)
        self._stream = None

    def _audio_cb(self, outdata: np.ndarray, frames: int, time_info, status) -> None:  # noqa: ANN001
        del time_info, status
        if self._device_rate == self.sample_rate_hz:
            pcm = self._pull_callback(frames)
            if pcm.shape != (frames, self.channels):
                outdata.fill(0.0)
                copy_n = min(frames, pcm.shape[0])
                outdata[:copy_n, :] = pcm[:copy_n, : self.channels]
            else:
                outdata[:] = pcm
            return

        # Device mixer rate differs from incoming stream rate (e.g., 44100 -> 48000 WASAPI)
        step = self.sample_rate_hz / float(self._device_rate)
        positions = self._src_phase + np.arange(frames, dtype=np.float64) * step
        next_phase = self._src_phase + frames * step
        int_consume = int(np.floor(next_phase))
        needed_len = max(int_consume, int(np.floor(positions[-1])) + 2) if frames > 0 else 0

        if self._hist.shape[0] < needed_len:
            fresh = self._pull_callback(needed_len - self._hist.shape[0])
            self._hist = fresh if self._hist.shape[0] == 0 else np.vstack([self._hist, fresh])

        idx0 = np.floor(positions).astype(np.int64)
        idx1 = idx0 + 1
        frac = (positions - idx0).astype(np.float32)[:, None]
        outdata[:] = self._hist[idx0] + frac * (self._hist[idx1] - self._hist[idx0])

        self._hist = self._hist[int_consume:]
        self._src_phase = next_phase - int_consume

    def start(self) -> None:
        if self._stream is not None:
            return
        self._src_phase = 0.0
        self._hist = np.zeros((0, self.channels), dtype=np.float32)
        try:
            self._device_rate = self.sample_rate_hz
            self._stream = self._sd.OutputStream(
                samplerate=self._device_rate,
                channels=self.channels,
                dtype="float32",
                blocksize=self.blocksize,
                latency="low",
                device=self.device,
                callback=self._audio_cb,
            )
        except self._sd.PortAudioError:
            info = self._sd.query_devices(self.device, "output")
            self._device_rate = int(round(info["default_samplerate"]))
            self._stream = self._sd.OutputStream(
                samplerate=self._device_rate,
                channels=self.channels,
                dtype="float32",
                blocksize=self.blocksize,
                latency="low",
                device=self.device,
                callback=self._audio_cb,
            )
        self._stream.start()

    def stop(self) -> None:
        if self._stream is not None:
            self._stream.stop()
            self._stream.close()
            self._stream = None

    def reconfigure(self, sample_rate_hz: int, channels: int) -> None:
        if sample_rate_hz == self.sample_rate_hz and channels == self.channels:
            return
        if self._stream is not None and channels == self.channels and self._device_rate == sample_rate_hz:
            self.sample_rate_hz = sample_rate_hz
            self._src_phase = 0.0
            return
        was_running = self._stream is not None
        self.stop()
        self.sample_rate_hz = sample_rate_hz
        self.channels = channels
        if was_running:
            self.start()


class WavCaptureSink(AudioOutputBase):
    """Paced or offline WAV file sink for headless verification and recording."""

    def __init__(
        self,
        pull_callback: Callable[[int], np.ndarray],
        wav_path: str,
        sample_rate_hz: int = 44100,
        bit_depth: int = 16,
        channels: int = 2,
    ) -> None:
        self._pull_callback = pull_callback
        self.wav_path = wav_path
        self.sample_rate_hz = sample_rate_hz
        self.bit_depth = bit_depth
        self.channels = channels
        self._wf: Optional[wave.Wave_write] = None
        self.frames_written = 0

    def start(self) -> None:
        self._wf = wave.open(self.wav_path, "wb")
        self._wf.setnchannels(self.channels)
        self._wf.setsampwidth(self.bit_depth // 8)
        self._wf.setframerate(self.sample_rate_hz)

    def pull_and_write(self, frames: int) -> np.ndarray:
        block = self._pull_callback(frames)
        if self._wf is not None:
            self._wf.writeframes(float32_to_pcm_bytes(block, self.bit_depth))
            self.frames_written += block.shape[0]
        return block

    def stop(self) -> None:
        if self._wf is not None:
            self._wf.close()
            self._wf = None

    def reconfigure(self, sample_rate_hz: int, channels: int, bit_depth: Optional[int] = None) -> None:
        new_bits = bit_depth if bit_depth is not None else self.bit_depth
        if sample_rate_hz == self.sample_rate_hz and channels == self.channels and new_bits == self.bit_depth:
            return
        self.sample_rate_hz = sample_rate_hz
        self.channels = channels
        self.bit_depth = new_bits
        if self._wf is not None:
            self._wf.close()
            self._wf = wave.open(self.wav_path, "wb")
            self._wf.setnchannels(self.channels)
            self._wf.setsampwidth(self.bit_depth // 8)
            self._wf.setframerate(self.sample_rate_hz)
            self.frames_written = 0
