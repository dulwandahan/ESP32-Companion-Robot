| Hardware pinout

ESP32-WROOM-32 DevKit, Professional Edition V2. GPIO numbers are not physical header positions.

![Signal wiring](wiring-diagram.png)

| Peripheral | Signal | ESP32 GPIO |
|---|---|---:|
| ILI9341 | SCK | 18 |
| ILI9341 | SDO / MISO | 19 |
| ILI9341 | SDI / MOSI | 23 |
| ILI9341 | CS | 5 |
| ILI9341 | DC | 27 |
| ILI9341 | RESET | 26 |
| XPT2046 | T_CLK | 18 |
| XPT2046 | T_DO | 19 |
| XPT2046 | T_DIN | 23 |
| XPT2046 | T_CS | 14 |
| XPT2046 | T_IRQ (optional; not used in V2) | 34 |
| microSD | SCK | 32 |
| microSD | MISO | 35 |
| microSD | MOSI | 33 |
| microSD | CS | 25 |
| DS1307 | SDA / SCL | 21 / 22 |
| MPU6050 | SDA / SCL | 21 / 22 |
| Head touch | Digital OUT | 4 |

The MPU6050 address is 0x69 (AD0 high); DS1307 uses 0x68. GPIO34 and GPIO35 are input-only. TFT pin assignments must also match the external TFT_eSPI User_Setup.h. Keep SD on its independent HSPI bus to avoid the observed shared-MISO conflict. All grounds must be common. See [power supply](power-supply.md) before connecting power.
