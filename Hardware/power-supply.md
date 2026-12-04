# PEACH | Power distribution

## Prototype topology

The DevKit is powered through its USB input; the TFT was wired to 3.3 V and the SD module used a separate 5 V feed. These are historical prototype connections, not a verified schematic for every breakout-board variant.

| Module | Supply guidance |
|---|---|
| ESP32 DevKit | Regulated 5 V through USB; onboard regulator supplies 3.3 V |
| TFT / XPT2046 | Confirm module rating; prototype TFT supply 3.3 V |
| microSD | 5 V only if the breakout explicitly supports it and has suitable regulation and logic translation; bare cards require 3.3 V |
| DS1307 | IC requires nominal 5 V; use bidirectional I²C level shifting if module pull-ups are to 5 V |
| MPU6050 | Verify breakout rating; use 3.3 V-compatible I²C signals |
| Head touch | Verify supply rating and 3.3 V-compatible output |

## Electrical precautions

- Tie all grounds together; never apply 5 V directly to ESP32 GPIOs.
- Check I²C pull-up voltage and SD MISO voltage with a meter before connecting the ESP32. Use appropriate level translation where needed.
- Do not connect separate supply outputs together or back-feed the DevKit USB rail.
- Keep SPI wires short and provide suitable local decoupling. Check rail voltage during Wi-Fi and SD writes.
- Verify RTC battery chemistry against the module's charging circuit; do not charge a non-rechargeable cell.

A regulated 5 V, 2 A USB source is a suggested starting point, not a measured requirement. Measure peak current and regulator temperature before final enclosure integration. SD corruption was observed during development; power integrity is one possible cause, not a confirmed diagnosis. Back up the card and test reliability before deployment.
