"""
PC Microphone UDP Audio Sender.

Captures live audio from a PC microphone (or Stereo Mix / line-in) via
sounddevice and streams it over UDP using the same 0xA55A / 0xA55B wire
protocol as the ESP32-S3 audio bridge so any receiver_app.py (or the C++
receiver) on this PC or another LAN device can play it back.
"""

from __future__ import annotations

import argparse
import queue
import socket
import sys
import threading
import time
from pathlib import Path
from typing import Optional

import numpy as np
import sounddevice as sd

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from receiver.python.protocol import (  # noqa: E402
    DEFAULT_UDP_PORT,
    float32_to_pcm_bytes,
    pack_audio_packet,
    pack_meta_packet,
)


def _frame_aligned_chunk(target_bytes: int, bit_depth: int, channels: int) -> int:
    frame_bytes = (bit_depth // 8) * channels
    return max(frame_bytes, (target_bytes // frame_bytes) * frame_bytes)


def _list_input_devices() -> None:
    devices = sd.query_devices()
    default_in = sd.default.device[0]
    print("Available audio input devices:")
    for idx, dev in enumerate(devices):
        if dev["max_input_channels"] > 0:
            marker = " [default]" if idx == default_in else ""
            print(
                f"  {idx:>2}: {dev['name']} "
                f"(in={dev['max_input_channels']}, default_sr={int(dev['default_samplerate'])} Hz){marker}"
            )


def stream_pc_mic(
    target_ip: str = "127.0.0.1",
    port: int = DEFAULT_UDP_PORT,
    device: Optional[int] = None,
    sample_rate_hz: int = 48000,
    bit_depth: int = 16,
    channels: int = 2,
    chunk_bytes: int = 1024,
    gain: float = 1.0,
    meta_interval_s: float = 0.5,
) -> None:
    dev_info = sd.query_devices(device, kind="input")
    max_in_ch = int(dev_info["max_input_channels"])
    if max_in_ch < 1:
        raise ValueError(f"Selected device has no input channels: {dev_info['name']}")

    capture_channels = min(channels, max_in_ch)
    aligned_chunk = _frame_aligned_chunk(chunk_bytes, bit_depth, channels)
    frame_bytes = (bit_depth // 8) * channels
    frames_per_pkt = aligned_chunk // frame_bytes

    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dest = (target_ip, port)
    audio_q: queue.Queue[np.ndarray] = queue.Queue(maxsize=64)
    stop_event = threading.Event()

    def _callback(indata: np.ndarray, frames: int, time_info: object, status: sd.CallbackFlags) -> None:
        if status:
            print(f"[MIC] status: {status}", file=sys.stderr)
        block = indata.copy()
        if capture_channels == 1 and channels == 2:
            block = np.repeat(block, 2, axis=1)
        elif block.shape[1] != channels:
            block = block[:, :channels]
        if gain != 1.0:
            block *= gain
        try:
            audio_q.put_nowait(block)
        except queue.Full:
            try:
                audio_q.get_nowait()
                audio_q.put_nowait(block)
            except queue.Empty:
                pass

    print(
        f"Streaming PC mic '{dev_info['name']}' -> udp://{target_ip}:{port} | "
        f"{bit_depth}-bit/{sample_rate_hz}Hz {channels}ch | "
        f"chunk={aligned_chunk}B ({frames_per_pkt} frames/pkt) | gain={gain:.2f}x"
    )
    print("Press Ctrl+C to stop.")

    seq_num = 0
    sent_pkts = 0
    sent_bytes = 0
    t0 = time.perf_counter()
    next_meta = t0
    next_stats = t0 + 2.0

    # Send initial format metadata immediately so the receiver locks on right away.
    meta_pkt = pack_meta_packet(sample_rate_hz, bit_depth, channels, aligned_chunk)
    sock.sendto(meta_pkt, dest)

    try:
        with sd.InputStream(
            device=device,
            samplerate=sample_rate_hz,
            channels=capture_channels,
            dtype="float32",
            blocksize=frames_per_pkt,
            callback=_callback,
        ):
            while not stop_event.is_set():
                try:
                    block = audio_q.get(timeout=0.25)
                except queue.Empty:
                    now = time.perf_counter()
                    if now >= next_meta:
                        sock.sendto(meta_pkt, dest)
                        next_meta = now + meta_interval_s
                    continue

                now = time.perf_counter()
                if now >= next_meta:
                    sock.sendto(meta_pkt, dest)
                    next_meta = now + meta_interval_s

                pcm_bytes = float32_to_pcm_bytes(block, bit_depth=bit_depth)
                ts_us = int((now - t0) * 1_000_000.0) & 0xFFFFFFFF
                pkt = pack_audio_packet(seq_num, ts_us, pcm_bytes)
                sock.sendto(pkt, dest)

                seq_num = (seq_num + 1) & 0xFFFFFFFF
                sent_pkts += 1
                sent_bytes += len(pcm_bytes)

                if now >= next_stats:
                    rms = float(np.sqrt(np.mean(np.square(block))))
                    print(f"[TX] pkts={sent_pkts} bytes={sent_bytes} rms={rms:.4f}")
                    next_stats = now + 2.0
    except KeyboardInterrupt:
        print("\nStopped.")
    finally:
        sock.close()


def main() -> None:
    parser = argparse.ArgumentParser(description="Stream PC microphone audio over UDP (0xA55A/0xA55B protocol)")
    parser.add_argument("--list-devices", action="store_true", help="List available input devices and exit")
    parser.add_argument("--device", type=int, default=None, help="Input device index (see --list-devices)")
    parser.add_argument("--target", default="127.0.0.1", help="Receiver IPv4 address (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=DEFAULT_UDP_PORT, help="Receiver UDP port (default: 5005)")
    parser.add_argument("--rate", type=int, choices=[44100, 48000], default=48000, help="Sample rate Hz (default: 48000)")
    parser.add_argument("--bits", type=int, choices=[16, 24], default=16, help="Bit depth (default: 16)")
    parser.add_argument("--channels", type=int, choices=[1, 2], default=2, help="Output stream channels (default: 2)")
    parser.add_argument("--chunk-bytes", type=int, default=1024, help="Target PCM chunk bytes (default: 1024)")
    parser.add_argument("--gain", type=float, default=1.0, help="Linear gain multiplier (default: 1.0)")
    args = parser.parse_args()

    if args.list_devices:
        _list_input_devices()
        return

    stream_pc_mic(
        target_ip=args.target,
        port=args.port,
        device=args.device,
        sample_rate_hz=args.rate,
        bit_depth=args.bits,
        channels=args.channels,
        chunk_bytes=args.chunk_bytes,
        gain=args.gain,
    )


if __name__ == "__main__":
    main()
