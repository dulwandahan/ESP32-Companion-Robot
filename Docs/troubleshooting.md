<!-- PEACH Embedded Interactive Platform | Professional Edition V2 -->

# Troubleshooting

Use Serial Monitor at 115200 baud. Test one subsystem at a time.

| Symptom | Checks and corrective actions |
|---|---|
| Blank TFT | Check TFT_eSPI driver/pins, power, ground and sprite allocation log. |
| Touch stuck or inaccurate | Check CS14, shared SPI signals, independent SD bus, rotation and raw calibration. |
| SD unavailable | Check CS25/SCK32/MISO35/MOSI33, safe signal levels, stable power and FAT32. Firmware mounts at 500 kHz with retries. |
| Photo unavailable | Verify path, 24-bit uncompressed BMP, dimensions and complete file length. |
| Video skips frames | Use 320 × 240 MJPEG at 8 FPS; lower quality if frames exceed 24,000 bytes. |
| Media sync fails | Verify Wi-Fi, raw URL, index.txt and revisions; inspect HTTP status, heap and largest block. |
| Wrong clock time | Check DS1307 battery, I2C wiring, NTP and configured UTC+05:30 offset. |
| Motion not detected | Check MPU6050 address 0x69, I2C and calibration. |
| Low memory | Retain 8-bit sprite; wait for network tasks and retry sync. |

## SD corruption or RAW partition

Stop writing immediately. Back up or recover readable files first. Check the removable drive identity carefully before formatting; formatting destroys existing data. Test the card with a full-capacity verification utility, restore known-good files to FAT32 and repeat controlled tests. Do not format the computer's internal drive. The earlier corruption issue remains unresolved.

## Reporting a reproducible issue

Include firmware version, board/core/library versions, wiring, supply details, SD card model, steps, expected behavior, actual behavior and sanitized serial logs. Never include passwords, PINs or personal media URLs.

---

*Reference: PEACH Professional Edition V2 firmware. Documentation is based on source inspection and prototype development history; V2 hardware validation is pending.*
