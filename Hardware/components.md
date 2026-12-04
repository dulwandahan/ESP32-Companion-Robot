# PEACH | Bill of materials

| Qty | Component | Role |
|---:|---|---|
| 1 | ESP32-WROOM-32 DevKit | Main controller, Wi-Fi and graphics |
| 1 | ILI9341 320 × 240 SPI TFT | Graphical display |
| 1 | XPT2046 resistive touch controller | Touch input (may be integrated on TFT board) |
| 1 | SPI microSD module and card | Local media and persistence |
| 1 | DS1307 RTC module with compatible backup battery | Offline timekeeping |
| 1 | MPU6050 module | Motion and tilt sensing |
| 1 | Digital head-touch sensor | Gesture and companion interaction |
| 1 | Regulated USB 5 V supply | Prototype power source |
| As needed | Jumper wires, connectors, compatible level shifters | Interconnect and voltage compatibility |

Exact module variants, battery chemistry, regulator ratings and current consumption have not been independently verified. DHT11 is not part of the current design. See [pinout](pinout.md) and [power supply](power-supply.md).
