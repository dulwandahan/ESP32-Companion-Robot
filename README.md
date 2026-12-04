<p align="center">
  <img src="assets/banner.svg" alt="PEACH — Embedded Interactive Platform" width="100%" />
</p>

<h1 align="center">PEACH | Embedded Interactive Platform</h1>
<p align="center"><b>Embedded firmware · Hardware integration · Interactive graphics · IoT</b></p>
<p align="center">
  <img alt="ESP32" src="https://img.shields.io/badge/MCU-ESP32--WROOM--32-26394D?style=flat-square" />
  <img alt="C++" src="https://img.shields.io/badge/Language-C%2B%2B-00599C?style=flat-square" />
  <img alt="Arduino" src="https://img.shields.io/badge/Framework-Arduino-00878F?style=flat-square" />
  <img alt="Version" src="https://img.shields.io/badge/Edition-Professional%20V2-E7A88C?style=flat-square" />
  <img alt="Status" src="https://img.shields.io/badge/Status-Prototype-64748B?style=flat-square" />
</p>
<p align="center"><a href="#overview">Overview</a> · <a href="#platform-capabilities">Features</a> · <a href="#hardware-architecture">Hardware</a> · <a href="#engineering-highlights">Engineering</a> · <a href="#getting-started">Setup</a> · <a href="#technical-documentation">Docs</a></p>

---

## Overview

**PEACH** is an ESP32-based desktop companion and interactive embedded platform that integrates a touch-driven graphical interface, motion sensing, real-time clock services, local multimedia and network-connected content synchronization on a resource-constrained microcontroller.

The project explores how display rendering, peripheral communication, storage and network operations can coexist within the limited internal memory of an ESP32-WROOM-32. Its Windows 8-inspired tile launcher provides a unified interface to multiple embedded applications without requiring an external computer during normal operation.

| Display | Clock interfaces | Arcade games | Peripheral buses |
|:---:|:---:|:---:|:---:|
| 320 × 240 | 8 | 4 | 2 SPI + I²C |

## Platform capabilities

| Application | Implementation |
|---|---|
| **Interactive Companion** | Procedural eye animations, head-touch reactions and motion-responsive expressions |
| **Clock Studio** | Eight clock faces, including animated, analog, digital and photo-based interfaces |
| **Focus Timer** | 25-minute countdown with checkpoint recovery |
| **Media Hub** | Image Library, MJPEG Video Player, Document Reader and slideshow |
| **Cloud Sync** | GitHub-hosted content manifests, file revisions, retry logic and local caching |
| **Motion Arcade** | Marble Maze, Heart Catcher, Peach Hop and Peach Says |
| **Local Gallery** | SD-based image browsing and photo-clock selection |
| **Network Settings** | On-device Wi-Fi configuration |
| **Weather** | Online weather conditions, temperature, humidity and wind information |
| **Timekeeping** | NTP synchronization with DS1307 RTC support for offline operation |

The interface uses a tile-based launcher, touch gestures and head-touch navigation. Animations and clock artwork are generated on-device; media is read from the SD card.

## Hardware architecture

<p align="center"><img src="hardware/system-architecture.svg" alt="PEACH system architecture" width="100%" /></p>

| Component | Role | Interface |
|---|---|---|
| ESP32-WROOM-32 DevKit | Main processing and wireless connectivity | Wi-Fi / GPIO |
| ILI9341 TFT | 320 × 240 graphical output | SPI |
| XPT2046 | Resistive touchscreen input | Shared display SPI |
| microSD module | Local media and synchronization cache | Independent HSPI |
| DS1307 | Battery-backed real-time clock | I²C |
| MPU6050 | Motion sensing and game controls | I²C |
| Head-touch sensor | Gesture input and companion interaction | Digital GPIO |

<details>
<summary><b>GPIO assignments and wiring diagram</b></summary>

| Interface | GPIO assignments |
|---|---|
| TFT | SCK 18, MISO 19, MOSI 23, CS 5, DC 27, RST 26 |
| Touch | SCK 18, MISO 19, MOSI 23, CS 14 |
| SD / HSPI | SCK 32, MISO 35, MOSI 33, CS 25 |
| RTC and MPU6050 | SDA 21, SCL 22 |
| Head touch | GPIO 4 |

<img src="hardware/wiring-diagram.png" alt="PEACH logical wiring diagram" width="100%" />

See [full pinout](hardware/pinout.md), [components](hardware/components.md) and [power supply precautions](hardware/power-supply.md). Verify module logic levels before wiring: ESP32 GPIO is not 5 V tolerant.

</details>

## Firmware architecture

```mermaid
flowchart TD
    A[Touch and motion input] --> B[Screen state and application logic]
    B --> C[Graphics and animation engine]
    C --> D[ILI9341 display]
    B --> E[Media engine]
    E --> F[SD storage]
    G[Wi-Fi services] --> H[Cloud synchronization]
    H --> F
    G --> I[Weather and NTP]
    I --> B
    J[RTC] --> B
```

The Arduino C++ firmware combines screen-state navigation, procedural graphics, peripheral drivers, media decoding and network services. The diagram is a conceptual view of the firmware responsibilities, not a claim that each block is a separate source module.

## Engineering highlights

### 01 — SPI bus isolation

During development, the SD module interfered with the shared MISO line and disrupted touchscreen readings. Moving storage to a dedicated HSPI bus restored touch operation in the earlier prototype while retaining the original display and touch interface.

### 02 — Memory-aware graphics and HTTPS synchronization

| Pixel buffer | Size |
|---|---:|
| Full RGB565 framebuffer | 153,600 B (150 KiB) |
| Default 8-bit sprite | 76,800 B (75 KiB) |
| RGB565 output scanline | 640 B |

The default 8-bit sprite halves pixel storage relative to a full RGB565 framebuffer. During HTTPS media synchronization, the firmware temporarily releases the sprite, draws progress directly to the TFT and recreates the sprite afterward. This makes approximately 75 KiB of pixel storage available for reuse, although the actual contiguous heap gain varies.

### 03 — Full-colour media rendering

BMP images are rendered using a source row and a 320-pixel RGB565 output row. This avoids allocating an additional full-colour framebuffer while preserving display colour fidelity. Image dimensions and file lengths are checked before rendering.

### 04 — Revision-based content synchronization

Remote `index.txt` manifests identify files and revisions. The firmware stages downloads in temporary files, validates content, retries transient failures and updates the local cache. Existing files are backed up during replacement. These measures reduce redundant transfers and mitigate interrupted downloads, but do not guarantee filesystem integrity during power loss.

### 05 — Motion and time integration

MPU6050 calibration and configurable axis mapping support motion-driven interactions. NTP corrects time when online, while the RTC maintains time without Wi-Fi.

Read the detailed [engineering challenges](docs/engineering-challenges.md) and [memory optimization](docs/memory-optimization.md) reports. Buffer sizes above are calculated pixel-storage requirements, not measured performance benchmarks.

## Getting started

1. Install Arduino IDE and Espressif ESP32 board support.
2. Install `TFT_eSPI`, `XPT2046_Touchscreen`, `RTClib` and `TJpg_Decoder`.
3. Configure TFT_eSPI for ILI9341, the documented pins and `LOAD_GFXFF`.
4. Open the firmware sketch in an identically named Arduino sketch folder.
5. Prepare a backed-up FAT32 SD card using the structure below.
6. Replace `MEDIA_REMOTE_URL` and `MEDIA_ACCESS_PIN` with your own non-sensitive demonstration configuration before building or publishing.
7. Select the appropriate ESP32 board and port, compile, upload and check Serial Monitor at 115200 baud.

### SD card layout

```text
SD:/
├── gallery/
├── clocks/
│   └── photo.bmp
└── media/
    ├── images/
    ├── videos/
    └── documents/
```

Supported media: uncompressed 24-bit BMP (up to 1600 pixels per dimension), MJPEG video (recommended 320 × 240 at 8 FPS), and plain-text documents. Remote cloud folders remain `photos/`, `videos/` and `letters/`, each with an `index.txt` manifest. Back up the cache before synchronization, since removed manifest entries can remove local files.

See the [installation guide](docs/installation.md) for media conversion commands and cloud configuration.

## Repository structure

```text
PEACH-Embedded-Platform/
├── README.md
├── assets/
│   └── banner.svg
├── firmware/
│   └── Peach/
│       └── Peach.ino
├── hardware/
│   ├── wiring-diagram.png
│   ├── system-architecture.svg
│   ├── pinout.md
│   ├── components.md
│   └── power-supply.md
└── docs/
    ├── architecture.md
    ├── installation.md
    ├── features.md
    ├── memory-optimization.md
    ├── engineering-challenges.md
    ├── troubleshooting.md
    └── future-improvements.md
```

## Technical documentation

| Document | Contents |
|---|---|
| [System Architecture](docs/architecture.md) | Hardware interfaces and firmware organization |
| [Installation](docs/installation.md) | Build, deployment and media configuration |
| [Features](docs/features.md) | Application capabilities |
| [Memory Optimization](docs/memory-optimization.md) | Framebuffers, TLS heap and media processing |
| [Engineering Challenges](docs/engineering-challenges.md) | Development problems and implemented solutions |
| [Troubleshooting](docs/troubleshooting.md) | Diagnostics and recovery procedures |
| [Future Improvements](docs/future-improvements.md) | Development roadmap |

## Development status and limitations

PEACH is a functional prototype project under continued development. Earlier firmware iterations were tested on physical hardware; Professional Edition V2 is a source-level refactor awaiting compilation and hardware regression testing.

- SD filesystem corruption was observed during earlier development; its root cause remains unverified.
- TLS certificate verification is disabled in the current prototype. Use only public demonstration content until certificate validation is implemented.
- The Media Hub PIN is a local interface restriction, not encryption or remote authentication.
- Library versions, current consumption and long-duration reliability have not been independently characterized.

## Roadmap

- Validate Professional Edition V2 on hardware and document reproducible build versions.
- Investigate SD reliability and power-loss recovery.
- Add certificate-validated HTTPS and separate private configuration from source code.
- Refactor the firmware into maintainable modules and add repeatable regression tests.
- Document enclosure development and measure power consumption.

## Developer

**Dulwan Dahan**  
Computer Systems Engineering undergraduate · Sri Lanka Institute of Information Technology (SLIIT)

Project focus: embedded systems, hardware–software integration, resource-constrained firmware and interactive device development.

## Acknowledgements

Built using the Arduino ESP32 ecosystem, TFT_eSPI, XPT2046_Touchscreen, RTClib and TJpg_Decoder. Weather data is provided by Open-Meteo. AI-assisted development and documentation supported the iterative design process.

## License

No project license is asserted here. Refer to the repository's LICENSE file if one is added. Third-party libraries retain their respective licenses.

---
<p align="center"><b>PEACH</b> · Embedded Interactive Platform</p>
<p align="center">Hardware integration • Firmware engineering • Interactive systems</p>
