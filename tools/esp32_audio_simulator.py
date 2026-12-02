"""
Hardware-Free ESP32-S3 UDP Stream Simulator.

Emulates the ESP32-S3 Dual-Core USB-C to Wi-Fi Audio Bridge sending 12-byte
0xA55A PCM packets (and optional 0xA55B metadata) over UDP with configurable:
  - Audio profile: 16/44100 (CD), 16/48000 (Studio), 24/48000 (Hi-Res)
  - Wi-Fi airtime jitter (--jitter-ms)
  - Packet loss (--loss-pct)
  - Packet reordering (--reorder-pct)
  - Crystal clock domain drift (--drift-ppm, e.g. +80 or -80)
"""

from __future__ import annotations

import argparse
import math
import random
import socket
import sys
import time
import wave
from pathlib import Path
from typing import Optional

import numpy as np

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


def stream_simulated_esp32(
    target_ip: str = "127.0.0.1",
    port: int = DEFAULT_UDP_PORT,
    sample_rate_hz: int = 44100,
    bit_depth: int = 16,
    channels: int = 2,
    duration_s: float = 5.0,
    chunk_bytes: int = 1024,
    jitter_ms: float = 0.0,
    loss_pct: float = 0.0,
    reorder_pct: float = 0.0,
    drift_ppm: float = 0.0,
    freq_left_hz: float = 440.0,
    freq_right_hz: float = 880.0,
    wav_path: Optional[str] = None,
    send_meta: bool = True,
    seed: int = 42,
) -> dict[str, int]:
    rng = random.Random(seed)
    sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    dest = (target_ip, port)

    aligned_chunk = _frame_aligned_chunk(chunk_bytes, bit_depth, channels)
    frame_bytes = (bit_depth // 8) * channels
    frames_per_pkt = aligned_chunk // frame_bytes

    wav_frames: Optional[np.ndarray] = None
    wav_pos = 0
    if wav_path:
        with wave.open(wav_path, "rb") as wf:
            assert wf.getnchannels() == channels, "WAV channel count mismatch"
            assert wf.getsampwidth() == 2, "Simulator WAV input supports 16-bit WAV"
            sample_rate_hz = wf.getframerate()
            raw = wf.readframes(wf.getnframes())
            wav_frames = (np.frombuffer(raw, dtype="<i2").reshape(-1, channels).astype(np.float32)) / 32768.0

    # Drift-adjusted packet interval (e.g. +100 ppm => sender is 0.01% faster => shorter interval)
    nominal_dt = frames_per_pkt / float(sample_rate_hz)
    actual_dt = nominal_dt / (1.0 + drift_ppm / 1_000_000.0)

    total_pkts = max(1, int(math.ceil(duration_s / actual_dt)))
    sent_pkts = 0
    dropped_pkts = 0
    reordered_pkts = 0
    held_packet: Optional[bytes] = None
    phase_sample = 0

    t0 = time.perf_counter()
    next_send = t0

    try:
        for seq_num in range(total_pkts):
            if send_meta and seq_num % 80 == 0:
                sock.sendto(
                    pack_meta_packet(sample_rate_hz, bit_depth, channels, aligned_chunk),
                    dest,
                )

            if wav_frames is not None:
                idxs = (np.arange(frames_per_pkt) + wav_pos) % wav_frames.shape[0]
                block = wav_frames[idxs]
                wav_pos = (wav_pos + frames_per_pkt) % wav_frames.shape[0]
            else:
                n_idx = np.arange(phase_sample, phase_sample + frames_per_pkt, dtype=np.float64)
                t_arr = n_idx / float(sample_rate_hz)
                left = 0.45 * np.sin(2.0 * np.pi * freq_left_hz * t_arr)
                right = 0.45 * np.sin(2.0 * np.pi * freq_right_hz * t_arr)
                block = np.column_stack([left, right]).astype(np.float32)
                phase_sample += frames_per_pkt

            pcm_bytes = float32_to_pcm_bytes(block, bit_depth=bit_depth)
            ts_us = int((time.perf_counter() - t0) * 1_000_000.0) & 0xFFFFFFFF
            pkt = pack_audio_packet(seq_num, ts_us, pcm_bytes)

            next_send += actual_dt
            jitter_s = (rng.uniform(0.0, jitter_ms) / 1000.0) if jitter_ms > 0.0 else 0.0
            sleep_s = (next_send + jitter_s) - time.perf_counter()
            if sleep_s > 0.0004:
                time.sleep(sleep_s)

            # Simulate packet loss
            if loss_pct > 0.0 and rng.uniform(0.0, 100.0) < loss_pct:
                dropped_pkts += 1
                continue

            # Simulate single-packet reordering
            if held_packet is not None:
                sock.sendto(pkt, dest)
                sock.sendto(held_packet, dest)
                held_packet = None
                sent_pkts += 2
                continue

            if reorder_pct > 0.0 and rng.uniform(0.0, 100.0) < reorder_pct:
                held_packet = pkt
                reordered_pkts += 1
                continue

            sock.sendto(pkt, dest)
            sent_pkts += 1

        if held_packet is not None:
            sock.sendto(held_packet, dest)
            sent_pkts += 1
    finally:
        sock.close()

    return {
        "total_seq": total_pkts,
        "sent_pkts": sent_pkts,
        "dropped_pkts": dropped_pkts,
        "reordered_pkts": reordered_pkts,
    }


def main() -> None:
    parser = argparse.ArgumentParser(description="ESP32-S3 UDP Audio Bridge Stream Simulator")
    parser.add_argument("--target", default="127.0.0.1", help="PC Receiver IP (default: 127.0.0.1)")
    parser.add_argument("--port", type=int, default=DEFAULT_UDP_PORT, help="UDP port (default: 5005)")
    parser.add_argument("--rate", type=int, choices=[44100, 48000], default=44100, help="Sample rate Hz")
    parser.add_argument("--bits", type=int, choices=[16, 24], default=16, help="Bit depth (16 or 24)")
    parser.add_argument("--duration", type=float, default=10.0, help="Stream duration in seconds")
    parser.add_argument("--chunk-bytes", type=int, default=1024, help="Target PCM chunk bytes")
    parser.add_argument("--jitter-ms", type=float, default=4.0, help="Simulated Wi-Fi jitter (ms)")
    parser.add_argument("--loss-pct", type=float, default=0.5, help="Simulated packet loss (%)")
    parser.add_argument("--reorder-pct", type=float, default=0.5, help="Simulated packet reorder (%)")
    parser.add_argument("--drift-ppm", type=float, default=60.0, help="Simulated crystal clock drift (ppm)")
    parser.add_argument("--wav", default=None, help="Optional 16-bit stereo WAV file to stream")
    args = parser.parse_args()

    print(
        f"Streaming simulated ESP32-S3 audio to udp://{args.target}:{args.port} | "
        f"{args.bits}-bit/{args.rate}Hz | jitter={args.jitter_ms}ms loss={args.loss_pct}% "
        f"reorder={args.reorder_pct}% drift={args.drift_ppm:+.1f}ppm"
    )
    res = stream_simulated_esp32(
        target_ip=args.target,
        port=args.port,
        sample_rate_hz=args.rate,
        bit_depth=args.bits,
        duration_s=args.duration,
        chunk_bytes=args.chunk_bytes,
        jitter_ms=args.jitter_ms,
        loss_pct=args.loss_pct,
        reorder_pct=args.reorder_pct,
        drift_ppm=args.drift_ppm,
        wav_path=args.wav,
    )
    print(f"Done: {res}")


if __name__ == "__main__":
    main()
