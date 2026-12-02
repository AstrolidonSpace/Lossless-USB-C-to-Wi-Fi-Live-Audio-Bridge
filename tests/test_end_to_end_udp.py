"""End-to-end live UDP tests: ESP32-S3 simulator -> PC AudioBridgeReceiver."""

import socket
import sys
import tempfile
import time
import unittest
import wave
from pathlib import Path

import numpy as np

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from receiver.python.protocol import pcm_bytes_to_float32  # noqa: E402
from receiver.python.receiver_app import AudioBridgeReceiver  # noqa: E402
from tools.esp32_audio_simulator import stream_simulated_esp32  # noqa: E402


def _free_udp_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.bind(("127.0.0.1", 0))
        return int(s.getsockname()[1])


class TestEndToEndUDPBridge(unittest.TestCase):
    def _run_profile_e2e(self, rate: int, bits: int) -> None:
        port = _free_udp_port()
        with tempfile.TemporaryDirectory() as tmpdir:
            wav_out = str(Path(tmpdir) / f"out_{bits}b_{rate}.wav")
            # Start receiver at default 16/44100 to also verify 0xA55B auto-format switching!
            rx = AudioBridgeReceiver(
                bind_ip="127.0.0.1",
                port=port,
                sample_rate_hz=44100,
                bit_depth=16,
                prebuffer_ms=20.0,
                resampler_mode="cubic",
                sink_type="wav",
                wav_out_path=wav_out,
                auto_format=True,
            )
            rx.start()
            try:
                stats = stream_simulated_esp32(
                    target_ip="127.0.0.1",
                    port=port,
                    sample_rate_hz=rate,
                    bit_depth=bits,
                    duration_s=1.2,
                    jitter_ms=2.0,
                    loss_pct=0.0,
                    reorder_pct=1.0,
                    drift_ppm=50.0,
                    freq_left_hz=440.0,
                    freq_right_hz=880.0,
                )
                time.sleep(0.15)
            finally:
                rx.stop()

            self.assertEqual(rx.sample_rate_hz, rate)
            self.assertEqual(rx.bit_depth, bits)
            self.assertGreater(rx.jitter_buffer.stats.packets_received, int(stats["sent_pkts"] * 0.9))
            self.assertEqual(rx.jitter_buffer.stats.packets_concealed, 0)

            with wave.open(wav_out, "rb") as wf:
                self.assertEqual(wf.getnchannels(), 2)
                self.assertEqual(wf.getframerate(), rate)
                self.assertEqual(wf.getsampwidth(), bits // 8)
                n_frames = wf.getnframes()
                self.assertGreater(n_frames, rate // 2)
                raw = wf.readframes(n_frames)
                audio = pcm_bytes_to_float32(raw, bit_depth=bits, channels=2)
                # Check non-silent audio arrived and peak amplitude matches ~0.45 sine
                rms = float(np.sqrt(np.mean(audio[-rate // 3 :] ** 2)))
                self.assertGreater(rms, 0.2)
                self.assertLess(rms, 0.45)

    def test_cd_lossless_16bit_44100_e2e(self) -> None:
        self._run_profile_e2e(rate=44100, bits=16)

    def test_studio_standard_16bit_48000_e2e(self) -> None:
        self._run_profile_e2e(rate=48000, bits=16)

    def test_hires_lossless_24bit_48000_e2e(self) -> None:
        self._run_profile_e2e(rate=48000, bits=24)


if __name__ == "__main__":
    unittest.main()
