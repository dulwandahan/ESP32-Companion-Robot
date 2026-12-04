<!-- PEACH Embedded Interactive Platform | Professional Edition V2 -->

# Installation and Setup

## Requirements

- ESP32-WROOM-32 development board, ILI9341 SPI TFT, XPT2046 touch controller, microSD module, DS1307 RTC, MPU6050 and head-touch sensor.
- Arduino IDE with Espressif ESP32 board support.
- Libraries: TFT_eSPI, XPT2046_Touchscreen, RTClib and TJpg_Decoder. Install dependencies requested by the library manager. SPI, Wire, Preferences, SD, WiFi, HTTPClient and FreeRTOS are provided by the ESP32 environment.

## Configure the display

Configure the active TFT_eSPI User_Setup.h for ILI9341 and the pins in [architecture.md](architecture.md). Enable LOAD_GFXFF. The firmware suggests SPI_FREQUENCY 40000000; reduce it if the display is unstable. The sketch uses TFT rotation 1, touch rotation 0, reversed X/Y and raw calibration limits 200–3900.

Check module voltage requirements before wiring. ESP32 GPIO is not 5 V tolerant; ensure DS1307 I2C pull-ups and SD signal levels are safe. Use a stable supply and common ground.

## Prepare the SD card

Back up the card first. Use FAT32 and create the following structure:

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

Images: uncompressed 24-bit BMP, maximum 1600 pixels per dimension. Videos: 320 × 240 MJPEG, target 8 FPS. Documents: plain text. Example conversion commands (FFmpeg):

```sh
ffmpeg -i input.jpg -vf "scale=320:240:force_original_aspect_ratio=increase,crop=320:240" -pix_fmt bgr24 photo.bmp
ffmpeg -i input.mp4 -vf "fps=8,scale=320:240:force_original_aspect_ratio=increase,crop=320:240" -an -c:v mjpeg -pix_fmt yuvj420p -huffman default -q:v 15 -f mjpeg demo.mjpeg
```

## Configure cloud content

Replace MEDIA_REMOTE_URL with the raw URL of your own public demo repository and change MEDIA_ACCESS_PIN. Do not publish personal media or credentials. The remote layout differs from the local layout:

| Remote directory | Local directory |
|---|---|
| photos/ | /media/images/ |
| videos/ | /media/videos/ |
| letters/ | /media/documents/ |

Each remote directory needs index.txt. Example for photos/index.txt:

```text
prototype.bmp|1
board.bmp|1
```

Increment the revision when replacing a file. Removing an entry can delete its local cached copy; a `# empty` index intentionally clears a section. Back up local media before syncing. The PIN is only a local UI deterrent; TLS certificate verification is disabled in this prototype.

## Build and verify

Save the sketch inside an identically named Arduino sketch folder (e.g. Peach/Peach.ino). Select the appropriate ESP32 board and serial port, compile and upload. Open Serial Monitor at 115200 baud. Verify display, touch, RTC, SD mount and motion before connecting Wi-Fi and syncing demo content. Library/core versions have not been pinned or independently build-tested for V2.

---

*Reference: PEACH Professional Edition V2 firmware. Documentation is based on source inspection and prototype development history; V2 hardware validation is pending.*
