<!-- PEACH Embedded Interactive Platform | Professional Edition V2 -->

# System Architecture

PEACH is an ESP32-based interactive desktop platform integrating a touch-driven graphical interface, motion sensing, timekeeping, local storage and network services.

## Hardware topology

```mermaid
flowchart TD
    ESP[ESP32-WROOM-32]
    ESP -->|SPI| TFT[ILI9341 TFT]
    ESP -->|Shared SPI| TOUCH[XPT2046 touch]
    ESP -->|Independent HSPI| SD[microSD]
    ESP -->|I2C| RTC[DS1307 RTC]
    ESP -->|Shared I2C| MPU[MPU6050]
    PET[Head touch input] -->|GPIO4| ESP
    ESP <-->|Wi-Fi| NET[GitHub / NTP / Weather]
```

| Interface | Signals | Peripheral |
|---|---|---|
| Display SPI | SCK 18, MISO 19, MOSI 23, CS 5, DC 27, RST 26 | ILI9341 |
| Touch SPI | SCK 18, MISO 19, MOSI 23, CS 14 | XPT2046 |
| HSPI | SCK 32, MISO 35, MOSI 33, CS 25 | microSD |
| I2C | SDA 21, SCL 22 | DS1307 and MPU6050 (0x69) |
| Digital input | GPIO4 | Head touch |

## Firmware organization

The Arduino sketch uses a screen-state enumeration to route input and rendering. The main loop services touch, media playback, Wi-Fi, motion, online services, games and timer updates. Weather and news fetching use FreeRTOS tasks; media synchronization is a blocking operation with cancellation checks. This is not a fully asynchronous operating system.

The display uses a 320 × 240 sprite for most UI rendering. Full-colour photos and low-memory synchronization progress can render directly to the TFT.

## Persistence and network data flow

Preferences retain settings such as Wi-Fi credentials and clock selection. The RTC supplies time independently of network availability; NTP corrects time when connected. SD storage contains media, revision manifests and alternating checkpoint records for recovery. Remote media indexes are fetched from GitHub and reconciled with the local cache.

See [memory management](memory-optimization.md) and [installation](installation.md).

---

*Reference: PEACH Professional Edition V2 firmware. Documentation is based on source inspection and prototype development history; V2 hardware validation is pending.*
