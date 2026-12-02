# Hardware Interface & Pin Mapping Guide

## 1. Board Selection Requirements

> **Important:** Development boards with only a single USB-C port wired through an external USB-to-UART bridge (e.g., CH340 or CP2102) **cannot** perform USB Audio. You must use an ESP32-S3 board that exposes the chip's native Full-Speed USB 1.1 OTG peripheral (`GPIO 19` / `GPIO 20`) and includes **at least 2 MB PSRAM**.

Recommended boards (pre-configured in `firmware/platformio.ini`):
- **ESP32-S3-DevKitC-1** (dual USB-C ports: one labeled `USB` for native OTG on GPIO 19/20, one labeled `UART` for CP2102/CH343 serial logging on GPIO 43/44)
- **Seeed Studio XIAO ESP32-S3** (native USB-C on GPIO 19/20; attach an external USB-UART adapter to GPIO 43/44 for serial logs)

---

## 2. Pin Mapping

| ESP32-S3 Signal | GPIO Pin | Hardware Connection | Functional Role |
|---|---|---|---|
| `USB_D-` | **GPIO 19** | USB-C Receptacle `D-` | Native USB OTG differential data negative |
| `USB_D+` | **GPIO 20** | USB-C Receptacle `D+` | Native USB OTG differential data positive |
| `VBUS / 5V` | **5V Rail** | USB-C `VBUS` (via Schottky diode) | Powers ESP32-S3 directly from smartphone battery |
| `UART0 TX / RX` | **GPIO 43 / 44** | Secondary USB-UART Port | Dedicated serial logging without disturbing USB Audio |

---

## 3. Smartphone USB-C OTG Wiring Notes

1. **Direct Dual-Port DevKit:** Plug your smartphone into the **`USB` (OTG)** port using a USB-C to USB-C OTG cable (or USB-C OTG adapter), and optionally plug your PC into the **`UART`** port for `pio device monitor` telemetry.
2. **Custom USB-C Breakout Wiring:**
   - Tie `CC1` and `CC2` to `GND` through separate **5.1 kΩ** resistors so the smartphone enters **USB Host (DFP)** mode and supplies 5V `VBUS`.
   - Route `VBUS` through a low-drop **Schottky diode** (e.g., `SS14` or `BAT54` rated ≥ 1 A) to the ESP32-S3 `5V` rail to prevent back-feeding the phone when simultaneously connected to a PC via UART.
   - Keep `D+` (GPIO 20) and `D-` (GPIO 19) traces matched in length and as short as possible.

---

## 4. Clean 2.4 GHz RF & Latency Checklist

- Position the ESP32-S3 antenna away from metal phone cases and USB-C shields.
- Ensure `esp_wifi_set_ps(WIFI_PS_NONE)` remains active (enabled in `wifi_udp_consumer.c`) so Wi-Fi modem sleep does not introduce 100–300 ms spikes.
- Connect the PC receiver to the same local 2.4 GHz / 5 GHz LAN router via Ethernet if possible for minimal wireless airtime contention.
