<!-- PEACH Embedded Interactive Platform | Professional Edition V2 -->

# Engineering Challenges

## 01 — Shared SPI contention

During prototype development, SD and touch shared an SPI bus. The SD module interfered with MISO, preventing reliable touch readings. The design separates storage onto HSPI while retaining display and touch on the original SPI bus. The earlier prototype recovered touch operation after this change.

## 02 — HTTPS memory pressure

Media downloads stalled during development when TLS and graphics allocations competed for memory. The firmware now releases the 8-bit display sprite during synchronization and restores it afterwards. Earlier prototype downloads were reported working after this change; V2 has not been independently retested.

## 03 — Colour fidelity versus RAM

An 8-bit sprite reduces memory usage but limits photo colour fidelity. The direct RGB565 scanline renderer preserves full display colour without allocating an additional 150 KiB framebuffer.

## 04 — Interrupted downloads and cache integrity

Downloads are staged in .part files, checked for length and validity, then renamed into place. Existing files are temporarily backed up during replacement. Transient failures trigger up to three attempts. Revision manifests reduce redundant transfers. These mechanisms mitigate failures but do not guarantee filesystem integrity during power loss.

## 05 — Motion and touch calibration

Touch orientation and accelerometer axis mapping are explicitly configurable. The MPU6050 is used for motion-responsive interaction and game controls; calibration accounts for the installed sensor orientation.

## Open issue

SD filesystem corruption was observed during earlier development. Its cause has not been established. Stable power, signal levels, card quality and interrupted writes should be investigated independently. Do not claim that retries or memory optimization resolve this issue.

---

*Reference: PEACH Professional Edition V2 firmware. Documentation is based on source inspection and prototype development history; V2 hardware validation is pending.*
