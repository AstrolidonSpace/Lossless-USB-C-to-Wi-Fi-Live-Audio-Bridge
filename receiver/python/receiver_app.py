"""
PC Receiver Software Pipeline for ESP32-S3 Lossless USB-C to Wi-Fi Audio Bridge.

Pipeline stages:
  1. Socket Ingestion Thread: UDP 0.0.0.0:5005, elevated SO_RCVBUF, 12-byte 0xA55A parsing
  2. Sequence-Ordered Jitter Buffer: 15-30 ms pre-buffer + Packet Loss Concealment
  3. Adaptive Drift Resampler + High-Priority OS Audio Output (WASAPI/PortAudio)
"""

from __future__ import annotations

import argparse
import socket
import threading
import time
from typing import Optional

import numpy as np

from .audio_output import AudioOutputBase, SoundDeviceOutput, WavCaptureSink
from .drift_resampler import AdaptiveDriftResampler
from .jitter_buffer import SequenceJitterBuffer
from .protocol import (
    DEFAULT_UDP_PORT,
    AudioPacket,
    MetaPacket,
    pcm_bytes_to_float32,
    unpack_packet,
)


class AudioBridgeReceiver:
    def __init__(
        self,
        bind_ip: str = "0.0.0.0",
        port: int = DEFAULT_UDP_PORT,
        sample_rate_hz: int = 44100,
        bit_depth: int = 16,
        channels: int = 2,
        prebuffer_ms: float = 22.0,
        plc_mode: str = "repeat",
        resampler_mode: str = "cubic",
        blocksize: int = 256,
        rcvbuf_bytes: int = 4 * 1024 * 1024,
        sink_type: str = "sounddevice",
        wav_out_path: Optional[str] = None,
        device: Optional[int | str] = None,
        auto_format: bool = True,
    ) -> None:
        self.bind_ip = bind_ip
        self.port = port
        self.sample_rate_hz = sample_rate_hz
        self.bit_depth = bit_depth
        self.channels = channels
        self.blocksize = blocksize
        self.rcvbuf_bytes = rcvbuf_bytes
        self.auto_format = auto_format
        self.sink_type = sink_type

        self.jitter_buffer = SequenceJitterBuffer(
            sample_rate_hz=sample_rate_hz,
            channels=channels,
            prebuffer_ms=prebuffer_ms,
            plc_mode=plc_mode,
        )
        self.resampler = AdaptiveDriftResampler(
            jitter_buffer=self.jitter_buffer,
            target_ms=prebuffer_ms,
            mode=resampler_mode,
        )

        self._output: Optional[AudioOutputBase] = None
        if sink_type == "sounddevice":
            self._output = SoundDeviceOutput(
                pull_callback=self.resampler.pull_resampled,
                sample_rate_hz=sample_rate_hz,
                channels=channels,
                blocksize=blocksize,
                device=device,
            )
        elif sink_type == "wav":
            if not wav_out_path:
                raise ValueError("wav_out_path is required when sink_type='wav'")
            self._output = WavCaptureSink(
                pull_callback=self.resampler.pull_resampled,
                wav_path=wav_out_path,
                sample_rate_hz=sample_rate_hz,
                bit_depth=bit_depth,
                channels=channels,
            )
        elif sink_type != "null":
            raise ValueError(f"Unsupported sink_type: {sink_type}")

        self._sock: Optional[socket.socket] = None
        self._stop_event = threading.Event()
        self._ingest_thread: Optional[threading.Thread] = None
        self._paced_thread: Optional[threading.Thread] = None
        self._bytes_received = 0
        self._meta_packets = 0
        self._invalid_packets = 0
        self._last_timestamp_us = 0
        self._captured_blocks: list[np.ndarray] = []

    def start(self) -> None:
        self._sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        try:
            self._sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, self.rcvbuf_bytes)
        except OSError:
            pass
        self._sock.bind((self.bind_ip, self.port))
        self._sock.settimeout(0.1)

        if self._output is not None:
            self._output.start()

        self._stop_event.clear()
        self._ingest_thread = threading.Thread(
            target=self._ingest_loop,
            name="udp-audio-ingest",
            daemon=True,
        )
        self._ingest_thread.start()

        if self.sink_type in ("null", "wav"):
            self._paced_thread = threading.Thread(
                target=self._paced_pull_loop,
                name="paced-audio-sink",
                daemon=True,
            )
            self._paced_thread.start()

    def stop(self) -> None:
        self._stop_event.set()
        if self._ingest_thread is not None:
            self._ingest_thread.join(timeout=1.0)
        if self._paced_thread is not None:
            self._paced_thread.join(timeout=1.0)
        if self._output is not None:
            self._output.stop()
        if self._sock is not None:
            self._sock.close()
            self._sock = None

    def _apply_format(self, sample_rate_hz: int, bit_depth: int, channels: int) -> None:
        if (
            sample_rate_hz == self.sample_rate_hz
            and bit_depth == self.bit_depth
            and channels == self.channels
        ):
            return
        self.sample_rate_hz = sample_rate_hz
        self.bit_depth = bit_depth
        self.channels = channels
        self.jitter_buffer.reconfigure(sample_rate_hz, channels)
        self.resampler.reset()
        if self._output is not None:
            if isinstance(self._output, WavCaptureSink):
                self._output.reconfigure(sample_rate_hz, channels, bit_depth=bit_depth)
            else:
                self._output.reconfigure(sample_rate_hz, channels)

    def _ingest_loop(self) -> None:
        assert self._sock is not None
        while not self._stop_event.is_set():
            try:
                datagram, _ = self._sock.recvfrom(4096)
            except socket.timeout:
                continue
            except OSError:
                break

            self._bytes_received += len(datagram)
            pkt = unpack_packet(datagram)
            if pkt is None:
                self._invalid_packets += 1
                continue

            if isinstance(pkt, MetaPacket):
                self._meta_packets += 1
                if self.auto_format:
                    self._apply_format(pkt.sample_rate_hz, pkt.bit_depth, pkt.channels)
                continue

            if isinstance(pkt, AudioPacket):
                self._last_timestamp_us = pkt.timestamp_us
                samples = pcm_bytes_to_float32(
                    pkt.pcm_bytes, bit_depth=self.bit_depth, channels=self.channels
                )
                self.jitter_buffer.push_packet(pkt.seq_num, samples)

    def _paced_pull_loop(self) -> None:
        """Simulated DAC clock pacing for 'null' and 'wav' sinks."""
        next_deadline = time.perf_counter()
        while not self._stop_event.is_set():
            block_dur = self.blocksize / float(self.sample_rate_hz)
            next_deadline += block_dur
            if isinstance(self._output, WavCaptureSink):
                block = self._output.pull_and_write(self.blocksize)
            else:
                block = self.resampler.pull_resampled(self.blocksize)
            if self.sink_type == "null":
                self._captured_blocks.append(block)
                if len(self._captured_blocks) > 400:
                    self._captured_blocks.pop(0)
            sleep_s = next_deadline - time.perf_counter()
            if sleep_s > 0.0005:
                time.sleep(sleep_s)
            elif sleep_s < -0.05:
                next_deadline = time.perf_counter()

    def get_captured_audio(self) -> np.ndarray:
        if not self._captured_blocks:
            return np.empty((0, self.channels), dtype=np.float32)
        return np.vstack(self._captured_blocks)


def main() -> None:
    parser = argparse.ArgumentParser(
        description="PC Receiver for ESP32-S3 Lossless USB-C to Wi-Fi Live Audio Bridge"
    )
    parser.add_argument("--bind", default="0.0.0.0", help="UDP bind address (default: 0.0.0.0)")
    parser.add_argument("--port", type=int, default=DEFAULT_UDP_PORT, help="UDP port (default: 5005)")
    parser.add_argument("--rate", type=int, choices=[44100, 48000], default=44100, help="Sample rate Hz")
    parser.add_argument("--bits", type=int, choices=[16, 24], default=16, help="Bit depth (16 or 24)")
    parser.add_argument("--prebuffer-ms", type=float, default=22.0, help="Jitter pre-buffer in ms (15-30)")
    parser.add_argument("--blocksize", type=int, default=256, help="Audio callback block size in frames")
    parser.add_argument(
        "--plc", choices=["repeat", "zero"], default="repeat", help="Packet loss concealment mode"
    )
    parser.add_argument(
        "--resampler",
        choices=["cubic", "linear", "zero_cross"],
        default="cubic",
        help="Method B adaptive drift resampler mode",
    )
    parser.add_argument(
        "--sink",
        choices=["sounddevice", "wav", "null"],
        default="sounddevice",
        help="Audio output backend",
    )
    parser.add_argument("--wav-out", default="bridge_capture.wav", help="WAV path if --sink wav")
    parser.add_argument("--device", default=None, help="Output device index or name for sounddevice")
    parser.add_argument("--no-auto-format", action="store_true", help="Ignore 0xA55B metadata packets")
    args = parser.parse_args()

    device_arg: Optional[int | str] = args.device
    if isinstance(device_arg, str) and device_arg.isdigit():
        device_arg = int(device_arg)

    receiver = AudioBridgeReceiver(
        bind_ip=args.bind,
        port=args.port,
        sample_rate_hz=args.rate,
        bit_depth=args.bits,
        prebuffer_ms=args.prebuffer_ms,
        plc_mode=args.plc,
        resampler_mode=args.resampler,
        blocksize=args.blocksize,
        sink_type=args.sink,
        wav_out_path=args.wav_out,
        device=device_arg,
        auto_format=not args.no_auto_format,
    )

    print(
        f"Listening on udp://{args.bind}:{args.port} | "
        f"Format={args.bits}-bit/{args.rate}Hz | Prebuffer={args.prebuffer_ms:.1f}ms | "
        f"Resampler={args.resampler} | Sink={args.sink}"
    )
    receiver.start()
    try:
        while True:
            time.sleep(1.0)
            st = receiver.jitter_buffer.stats
            tel = receiver.resampler.telemetry()
            occ = receiver.jitter_buffer.occupancy_ms()
            print(
                f"[RX] fmt={receiver.bit_depth}b/{receiver.sample_rate_hz}Hz "
                f"pkts={st.packets_received} meta={receiver._meta_packets} bytes={receiver._bytes_received} "
                f"reord={st.packets_reordered} plc={st.packets_concealed} underrun={st.underruns} | "
                f"buf={occ:.1f}ms (ema={tel.ema_depth_ms:.1f}ms) | "
                f"drift={tel.drift_ppm:+.1f}ppm"
            )
    except KeyboardInterrupt:
        print("\nStopping receiver...")
    finally:
        receiver.stop()


if __name__ == "__main__":
    main()
