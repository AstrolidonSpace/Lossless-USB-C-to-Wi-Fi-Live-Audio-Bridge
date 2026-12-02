# Lossless USB-C to Wi-Fi Live Audio Bridge (ESP32-S3)

End-to-end implementation of the **Lossless USB-C to Wi-Fi Live Audio Bridge** architecture:
- **Dual-Core ESP32-S3 PlatformIO + ESP-IDF Firmware** ([`firmware/`](firmware/platformio.ini))
- **Low-Latency 12-Byte UDP Protocol (`0xA55A`)** across 16-bit/44.1 kHz, 16-bit/48.0 kHz, and 24-bit/48.0 kHz stereo profiles
- **PC Receiver Software Pipeline** in both **Python** ([`receiver/python/`](receiver/python/receiver_app.py)) and **C++17 WASAPI/PortAudio** ([`receiver/cpp/`](receiver/cpp/src/main.cpp))
- **Hardware-Free ESP32-S3 UDP Stream Simulator & Automated Test Suite** ([`tools/esp32_audio_simulator.py`](tools/esp32_audio_simulator.py), [`tests/`](tests/))

---

## Architecture Overview

| Stage | Core / Thread | Responsibility |
|---|---|---|
| **USB OTG Audio Producer** | ESP32-S3 **Core 0 (`PRO_CPU`)** | TinyUSB UAC2 speaker (`16/24-bit`, `44.1/48 kHz`), Isochronous OUT RX, **Method A** 10.14/16.16 USB Asynchronous Feedback, writes to lock-free internal SRAM ring buffer |
| **Wi-Fi UDP Consumer** | ESP32-S3 **Core 1 (`APP_CPU`)** | LwIP TCP/IP stack + `WIFI_PS_NONE`, drains ring buffer into frame-aligned chunks (~1024 B), prepends 12-byte little-endian `0xA55A` header, dispatches via non-blocking `sendto()` |
| **PC Receiver Service** | Host Ingestion + Audio Callback | Elevated `SO_RCVBUF` UDP listener (`0.0.0.0:5005`), sequence-ordered jitter buffer (15–30 ms), Packet Loss Concealment (PLC), **Method B** cubic/linear/zero-crossing drift resampler, WASAPI/sounddevice out |

---

## Supported Audio Profiles

| Audio Profile | Bit Depth & Rate | Raw PCM Bitrate | Payload / 1 ms Frame | UDP Rate (~1024 B) |
|---|---|---|---|---|
| **CD Lossless (Default)** | `16-bit / 44.1 kHz` Stereo | 1.411 Mbps (176.4 KB/s) | 176.4 bytes/ms | ~172 pkt/s |
| **Studio Standard** | `16-bit / 48.0 kHz` Stereo | 1.536 Mbps (192.0 KB/s) | 192.0 bytes/ms | ~188 pkt/s |
| **Hi-Res Lossless** | `24-bit / 48.0 kHz` Stereo | 2.304 Mbps (288.0 KB/s) | 288.0 bytes/ms | ~281 pkt/s |

---

## 1. Building & Flashing ESP32-S3 Firmware (PlatformIO)

1. Configure your Wi-Fi credentials and PC IPv4 address via `menuconfig` (or edit `firmware/src/Kconfig.projbuild` / `sdkconfig.defaults`):
   ```bash
   cd firmware
   pio run -e esp32-s3-devkitc-1 -t menuconfig
   ```
   Navigate to **`Lossless USB-C to Wi-Fi Audio Bridge`** and set:
   - `Wi-Fi SSID`
   - `Wi-Fi Password`
   - `PC Receiver IPv4 Address`
   - `PC Receiver UDP Port` (default `5005`)

2. Build & flash via the **secondary UART0 port** (`GPIO 43/44`):
   ```bash
   # For ESP32-S3-DevKitC-1
   pio run -e esp32-s3-devkitc-1 -t upload
   pio device monitor -e esp32-s3-devkitc-1

   # Or for Seeed Studio XIAO ESP32-S3
   pio run -e seeed_xiao_esp32s3 -t upload
   ```

3. Connect your smartphone to the **native USB-C OTG port** (`GPIO 19/20`). See [`docs/HARDWARE_WIRING.md`](docs/HARDWARE_WIRING.md) for wiring details.

---

## 2. Running the PC Receiver

### Option A: Python Receiver (`sounddevice` + `numpy`)
```bash
pip install -r receiver/python/requirements.txt
python -m receiver.python.receiver_app --port 5005 --prebuffer-ms 22 --resampler cubic --plc repeat
```

### Option B: Native C++17 WASAPI / PortAudio Receiver
```bash
cd receiver/cpp
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/Release/wifi_audio_receiver.exe --port 5005 --prebuffer-ms 22
```

---

## 3. Hardware-Free Simulation & Automated Verification

Test the receiver pipeline locally without ESP32-S3 hardware:

```bash
# Terminal 1: Start PC receiver (e.g., saving to WAV or playing through speakers)
python -m receiver.python.receiver_app --port 5005 --sink wav --wav-out test_out.wav

# Terminal 2: Simulate an ESP32-S3 streaming 24-bit/48kHz Hi-Res with Wi-Fi jitter + clock drift
python tools/esp32_audio_simulator.py --target 127.0.0.1 --port 5005 --bits 24 --rate 48000 --jitter-ms 4 --loss-pct 0.5 --drift-ppm 80
```

Run the full unit and end-to-end UDP test suite:
```bash
python -m unittest discover -s tests -v
```
