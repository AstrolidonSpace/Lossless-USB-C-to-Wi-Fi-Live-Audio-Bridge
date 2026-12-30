"""
Local HTTP server for the ESP32-S3 Audio Bridge Web Flasher.

Usage:
    python tools/web_flasher/serve.py
    python tools/web_flasher/serve.py --port 8080 --sync-build
"""

from __future__ import annotations

import argparse
import functools
import http.server
import os
import shutil
import socketserver
import webbrowser
from pathlib import Path

HERE = Path(__file__).resolve().parent
REPO_ROOT = HERE.parents[1]
FIRMWARE_OUT = HERE / "firmware"

BUILD_SOURCES = [
    (Path(os.environ.get("LOCALAPPDATA", "")) / "idf_builds" / "esp32s3_audio_bridge", "ESP-IDF (%LOCALAPPDATA%)"),
    (REPO_ROOT / "firmware" / "build", "ESP-IDF (firmware/build)"),
]

BIN_FILES = [
    ("bootloader/bootloader.bin", "bootloader.bin"),
    ("partition_table/partition-table.bin", "partition-table.bin"),
    ("esp32s3_wifi_audio_bridge.bin", "esp32s3_wifi_audio_bridge.bin"),
]


class NoCacheHandler(http.server.SimpleHTTPRequestHandler):
    extensions_map = {
        **http.server.SimpleHTTPRequestHandler.extensions_map,
        ".js": "application/javascript",
        ".mjs": "application/javascript",
        ".css": "text/css",
        ".bin": "application/octet-stream",
    }

    def end_headers(self) -> None:
        self.send_header("Cache-Control", "no-store")
        super().end_headers()


def sync_build_binaries() -> None:
    FIRMWARE_OUT.mkdir(parents=True, exist_ok=True)
    for src_root, label in BUILD_SOURCES:
        if not src_root.exists():
            continue
        copied = 0
        for rel_src, dst_name in BIN_FILES:
            src = src_root / rel_src
            if src.is_file():
                dst = FIRMWARE_OUT / dst_name
                shutil.copy2(src, dst)
                print(f"Copied [{label}] {src} -> {dst} ({dst.stat().st_size:,} B)")
                copied += 1
        if copied > 0:
            return
    print("Warning: Could not find built .bin files to sync. You can still drag & drop .bin files in the browser.")


def main() -> None:
    parser = argparse.ArgumentParser(description="Serve the ESP32-S3 Web Flasher on localhost")
    parser.add_argument("--port", type=int, default=8080, help="HTTP port (default: 8080)")
    parser.add_argument("--sync-build", action="store_true", help="Copy latest compiled .bin files into ./firmware/")
    parser.add_argument("--no-open", action="store_true", help="Do not open the browser automatically")
    args = parser.parse_args()

    if args.sync_build:
        sync_build_binaries()

    handler = functools.partial(NoCacheHandler, directory=str(HERE))
    url = f"http://localhost:{args.port}/"
    socketserver.TCPServer.allow_reuse_address = True

    with socketserver.TCPServer(("127.0.0.1", args.port), handler) as httpd:
        print(f"ESP32-S3 Web Flasher running at {url}")
        print("Open in Chrome, Edge, Opera, or Brave (Web Serial API required).")
        print("Press Ctrl+C to stop.")
        if not args.no_open:
            webbrowser.open(url)
        try:
            httpd.serve_forever()
        except KeyboardInterrupt:
            print("\nStopped.")


if __name__ == "__main__":
    main()
