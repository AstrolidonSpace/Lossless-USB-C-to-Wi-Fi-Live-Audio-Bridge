# Lossless USB-C to Wi-Fi Live Audio Bridge (ESP32-S3)

Low-latency, bit-exact **USB Audio Class 2.0 (UAC2) -> Wi-Fi UDP -> PC Speaker** live audio bridge built on dual-core **ESP32-S3** hardware. Plug your Android smartphone, iPhone, or computer into the ESP32-S3's native USB-C OTG port and stream uncompressed 16/24-bit PCM audio over local Wi-Fi to your PC speakers or headphones with adaptive clock-drift compensation.

```
┌───────────────────────────┐   USB 2.0 FS (UAC2)   ┌──────────────────────────────────┐    Wi-Fi UDP :5005    ┌──────────────────────────────┐
│  Smartphone / Host PC     │ ────────────────────▶ │  ESP32-S3 Dual-Core Firmware     │ ────────────────────▶ │  PC Receiver (Python / C++)  │
│  (OTG Audio Output / DAC) │ ◀──────────────────── │  Core 0: TinyUSB UAC2 + Async FB │   12B Hdr + Raw PCM   │  • Sequence Jitter Buffer    │
└───────────────────────────┘   Method A Feedback   │  Core 1: LwIP UDP (WIFI_PS_NONE) │   0xA55A / 0xA55B     │  • Method B Drift Resampler  │
                                                    └──────────────────────────────────┘                       │  • WASAPI / PortAudio Output │
                                                                                                               └──────────────────────────────┘
```

---

## Features & Architecture

| Stage | Core / Thread | Responsibility |
|---|---|---|
| **USB OTG Audio Producer** | ESP32-S3 **Core 0 (`PRO_CPU`)** | TinyUSB UAC2 speaker (`16-bit` Alt 1 & `24-bit` Alt 2 @ `44.1/48 kHz`), Isochronous OUT RX, **Method A** `10.14`/`16.16` explicit USB async feedback (`EP 0x81`), lock-free SPSC ring buffer in internal SRAM (`16 KB`) |
| **Wi-Fi UDP Consumer** | ESP32-S3 **Core 1 (`APP_CPU`)** | Low-latency 2.4 GHz STA (`WIFI_PS_NONE`, `WIFI_BW_HT20`), frame-aligned chunking (`~1024 B`), 12-byte little-endian `0xA55A` audio headers + periodic `0xA55B` format metadata packets over non-blocking `sendto()` |
| **PC Receiver Service** | Host Ingestion + Audio Callback | High-`SO_RCVBUF` UDP listener (`0.0.0.0:5005`), sequence-ordered jitter buffer (`15–30 ms` target), Packet Loss Concealment (PLC), **Method B** cubic/linear/zero-crossing drift resampler, native sample-rate fallback & speaker output |

### Supported Audio Profiles

| Profile | Format | Raw Bitrate | USB Max Packet Size | UDP Rate (~1024 B chunks) |
|---|---|---|---|---|
| **CD Lossless** | `16-bit / 44.1 kHz` Stereo | 1.411 Mbps | `196 B` (`Alt 1`) | ~172 pkt/s |
| **Studio Standard** | `16-bit / 48.0 kHz` Stereo | 1.536 Mbps | `196 B` (`Alt 1`) | ~188 pkt/s |
| **Hi-Res Lossless** | `24-bit / 48.0 kHz` Stereo | 2.304 Mbps | `294 B` (`Alt 2`) | ~281 pkt/s |

### Repository Layout

- [`firmware/`](firmware/) — ESP-IDF v5.x + PlatformIO dual-core ESP32-S3 C firmware
- [`receiver/python/`](receiver/python/receiver_app.py) — Cross-platform Python receiver (`sounddevice` + `numpy`)
- [`receiver/cpp/`](receiver/cpp/src/main.cpp) — Native C++17 WASAPI/PortAudio receiver
- [`tools/esp32_audio_simulator.py`](tools/esp32_audio_simulator.py) — Hardware-free UDP audio stream generator with jitter, packet loss & clock-drift simulation
- [`tests/`](tests/) — Automated unit & end-to-end UDP pipeline tests
- [`docs/HARDWARE_WIRING.md`](docs/HARDWARE_WIRING.md) — Pinout, USB-C CC resistors, OTG power protection & RF checklist

---

## Hardware Requirements & Dual-Port Wiring

You need an **ESP32-S3** board that exposes the chip's **native Full-Speed USB OTG peripheral (`GPIO 19` D- / `GPIO 20` D+)** and has **>= 2 MB PSRAM** (Octal PSRAM is configured by default with graceful SRAM fallback via `CONFIG_SPIRAM_IGNORE_NOTFOUND=y`):

- **ESP32-S3-DevKitC-1** (has **two** USB-C ports: **`USB`** = native OTG Audio on `GPIO 19/20`, **`UART`** = CH343/CP2102 serial flashing & logs on `GPIO 43/44`)
- **Seeed Studio XIAO ESP32-S3** (`firmware/platformio.ini` includes `-e seeed_xiao_esp32s3`)

> **Important Dual-Port Note:**
> - Always flash and read serial logs using the **`UART`** port (`GPIO 43/44`).
> - Always plug your **phone (USB-C OTG)** or **audio host PC** into the **`USB`** port (`GPIO 19/20`).
> - Your phone/host PC supplies 5V over OTG—see [`docs/HARDWARE_WIRING.md`](docs/HARDWARE_WIRING.md) if wiring a custom USB-C breakout (`5.1 kΩ` CC resistors + Schottky VBUS protection).

---

## Step 1: Configure Wi-Fi & Target PC IP

The ESP32-S3 connects to a **2.4 GHz Wi-Fi network** (`ESP32-S3` does not have 5 GHz radio hardware) and streams UDP packets to your PC's LAN IPv4 address on port `5005`. Your PC can be on Ethernet or the 5 GHz band of the same router as long as both are on the same LAN subnet.

1. Find your PC's local IPv4 address:
   - **Windows PowerShell:** `ipconfig` (look for your active Wi-Fi/Ethernet `IPv4 Address`, e.g., `192.168.1.50`)
   - **macOS / Linux:** `ip addr` or `ifconfig`

2. Configure Wi-Fi credentials & target IP using `menuconfig` (**recommended** so personal credentials stay inside the gitignored `firmware/sdkconfig` file):
   ```powershell
   # Using ESP-IDF CLI
   cd firmware
   idf.py menuconfig

   # Or using PlatformIO
   .\build_pio.cmd -Env esp32-s3-devkitc-1 -Target menuconfig
   ```
   Open **`Lossless USB-C to Wi-Fi Audio Bridge`** and set:
   - **`Wi-Fi SSID`** *(your 2.4 GHz SSID)*
   - **`Wi-Fi Password`**
   - **`PC Receiver IPv4 Address`** *(your PC's IPv4 address)*
   - **`PC Receiver UDP Port`** *(default: `5005`)*

---

## Step 2: Build & Flash the Firmware

### Option A: Native ESP-IDF CLI (Recommended, v5.1+)

> **Windows / OneDrive / Path Spaces Note:** If your workspace folder path contains spaces or is inside OneDrive, pass an external build directory (`-B`) so CMake/Ninja builds cleanly without OneDrive file locks.

```powershell
# From the firmware/ directory with ESP-IDF exported:
cd firmware
idf.py -B %LOCALAPPDATA%\idf_builds\esp32s3_audio_bridge -p COM9 flash monitor
```
*(Replace `COM9` with your board's **`UART`** COM port, or `/dev/ttyUSB0` on Linux/macOS. On a brand-new board or after switching routers, run `erase-flash flash` once to clear stale NVS Wi-Fi calibration.)*

### Option B: PlatformIO (with Windows Helper)

On standard space-free paths:
```bash
cd firmware
pio run -e esp32-s3-devkitc-1 -t upload
pio device monitor -e esp32-s3-devkitc-1
```

On Windows paths with spaces / OneDrive, use the included wrapper [`firmware/build_pio.cmd`](firmware/build_pio.cmd):
```powershell
cd firmware
.\build_pio.cmd -Env esp32-s3-devkitc-1 -Target upload,monitor
```

### Expected UART Boot Telemetry

When connected to Wi-Fi and ready, the **`UART`** monitor prints every 2 seconds:
```text
I (2300) wifi_udp_core1: Wi-Fi got IP: 192.168.1.42
I (2301) wifi_udp_core1: Streaming target: 192.168.1.50:5005
I (4300) audio_bridge_main: UAC[IDLE 16-bit/44100Hz rx=0 fb=0] RB=0% (ovf=0) | WiFi[UP -45dBm] UDP tx=0 err=0
```

---

## Step 3: Install & Run the PC Receiver

### Option A: Python Receiver (`sounddevice` + `numpy`)

1. Install dependencies (from the repo root):
   ```powershell
   pip install -r receiver/python/requirements.txt
   ```
2. List your PC audio output devices to find your speakers/headphones index:
   ```powershell
   python -m sounddevice
   ```
   Look for your preferred WASAPI/MME output device index (e.g., `13` for `Speakers (Realtek(R) Audio)` via Windows WASAPI).
3. Start the receiver:
   ```powershell
   python -m receiver.python.receiver_app --port 5005 --device 13 --prebuffer-ms 22 --resampler cubic --plc repeat
   ```
   *(You can omit `--device` to use your system default output device, **unless** you are self-testing USB audio from the same PC—in that case, always pass `--device <speaker_index>` so desktop audio routed into the ESP32-S3 doesn't loop back into itself.)*

   **CLI Options:**
   - `--bind 0.0.0.0` / `--port 5005`: UDP listen address and port
   - `--prebuffer-ms 22.0`: Target jitter buffer depth in ms (`15–30 ms` recommended)
   - `--resampler {cubic,linear,zero_cross}`: Adaptive drift compensation algorithm
   - `--plc {repeat,zero}`: Packet Loss Concealment behavior on sequence gaps
   - `--sink {sounddevice,wav,null}`: Output to live speakers, record directly to WAV (`--wav-out out.wav`), or run headless telemetry
   - `--no-auto-format`: Disable automatic `0xA55B` rate/bit-depth switching

> **Windows Firewall Note:** Allow **Private network** UDP inbound traffic for Python (`python.exe`) on port `5005` when prompted by Windows Defender Firewall, or incoming audio packets from the ESP32-S3 will be blocked.

### Option B: Native C++17 Receiver (WASAPI / PortAudio)

```bash
cd receiver/cpp
cmake -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build --config Release
./build/Release/wifi_audio_receiver.exe --port 5005 --prebuffer-ms 22
```

---

## Step 4: Connect Phone or Host & Stream Audio

1. Keep `receiver_app.py` running on your PC.
2. Plug your **Android / iOS phone** into the ESP32-S3's **`USB`** port (`GPIO 19/20`) using a USB-C OTG cable (USB-C to USB-C cable directly on modern phones), or plug it into a host computer's USB port.
   - If your PC already defaults audio to your headphones, you can still self-test by setting Windows **Output Device** to **`Speakers (Wi-Fi Lossless Audio Output)`** while passing `--device <your_headphones_id>` to `receiver_app.py`.
3. Play audio from any app (Spotify, YouTube, Apple Music, local FLAC/WAV player).
4. Both terminals confirm live streaming:
   - **ESP32-S3 UART0:** `UAC[STREAM 16-bit/48000Hz rx=... fb=...] RB=2% (ovf=0) | WiFi[UP -45dBm] UDP tx=... err=0`
   - **PC Receiver:** `[RX] fmt=16b/48000Hz pkts=... meta=... bytes=... reord=0 plc=0 underrun=0 | buf=22.0ms | drift=+12.4ppm`

---

## Hardware-Free Simulation & Automated Tests

Verify the entire UDP wire protocol, jitter buffer, PLC, drift resampler, and WAV capture pipeline locally without ESP32-S3 hardware:

```powershell
# Run full automated test suite (protocol, ring buffer & UDP integration)
python -m unittest discover -s tests -v
```

```powershell
# Terminal 1: Capture simulated stream to WAV
python -m receiver.python.receiver_app --port 5005 --sink wav --wav-out bridge_capture.wav

# Terminal 2: Simulate 24-bit/48 kHz Hi-Res streaming with Wi-Fi jitter, loss & drift
python tools/esp32_audio_simulator.py --target 127.0.0.1 --port 5005 --bits 24 --rate 48000 --jitter-ms 4 --loss-pct 0.5 --drift-ppm 80
```

---

## Troubleshooting

| Symptom | Cause & Fix |
|---|---|
| `meta > 0` increases every 500 ms, but `pkts=0` | Wi-Fi works (`0xA55B` keepalives arrive), but no audio is currently playing into the ESP32-S3 USB device. On Android, make sure an app is actively playing and OTG is enabled in phone settings (some Xiaomi/OPPO/OnePlus/Vivo phones disable OTG after 10 min idle). On Windows, select **`Speakers (Wi-Fi Lossless Audio Output)`** as your playback device. |
| `meta=0` and `pkts=0` on PC receiver | Check that: (1) ESP32-S3 is connected to **2.4 GHz** Wi-Fi (not 5 GHz), (2) `CONFIG_AUDIO_BRIDGE_TARGET_IP` matches your PC's current IPv4, (3) Windows Firewall isn't blocking UDP `5005` on Private networks. |
| Wi-Fi fails with `reason=2 (AUTH_EXPIRE)` | Usually caused by 20/40 MHz bandwidth mismatch, PMF incompatibility, or stale NVS RF calibration. Firmware forces `WIFI_BW_HT20` + mixed `WPA_WPA2_PSK`; run `idf.py erase-flash flash` once to reset NVS RF data. |
| `PortAudioError: Invalid sample rate [PaErrorCode -9997]` | Windows WASAPI shared-mode output devices often lock to `48000 Hz`. [`SoundDeviceOutput`](receiver/python/audio_output.py) automatically falls back to your device's native rate and resamples transparently, or pass an explicit WASAPI `--device <idx>`. |
| `CMake` fails on Windows with whitespace / OneDrive errors | Use `idf.py -B %LOCALAPPDATA%\idf_builds\esp32s3_audio_bridge ...` for ESP-IDF, or `.\build_pio.cmd` inside `firmware/` for PlatformIO. |
| Android enumerates `Alt 1` (`16-bit`) cleanly, `Alt 2` (`24-bit`) works on PC, but `rx=0` on phone | Fixed in [`usb_uac_producer.c`](firmware/src/usb_uac_producer.c) via `tud_audio_set_itf_close_EP_cb` resetting `DOEPCTL1` so TinyUSB `0.15.0` does not OR `Alt 1` (`196 B`) and `Alt 2` (`294 B`) endpoint `MPSIZ` values (`0x1E6 = 486 B`) across alternate interface switches. |
