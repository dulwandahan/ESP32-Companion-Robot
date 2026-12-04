<!-- PEACH Embedded Interactive Platform | Professional Edition V2 -->

# Memory Optimization

The ESP32-WROOM-32 has constrained internal RAM. Graphics buffers and network allocations compete for contiguous heap space.

## Framebuffer budget

| Buffer | Calculation | Pixel storage |
|---|---|---:|
| RGB565 full frame | 320 × 240 × 2 | 153,600 B (150 KiB) |
| 8-bit full frame | 320 × 240 | 76,800 B (75 KiB) |
| RGB565 output scanline | 320 × 2 | 640 B |

These are theoretical pixel-buffer sizes, excluding library overhead and other allocations. The default sprite is 8-bit. Full-colour BMP rendering uses a source row and RGB565 output row instead of allocating another full frame. At the maximum supported BMP width of 1600, the source row is 4800 bytes plus the 640-byte output row.

## TLS memory strategy

`mediaSyncAll()` waits for weather/news tasks, checks the largest available heap block (30,000-byte threshold), stops video, releases the sprite, draws progress directly to the TFT, synchronizes files and recreates the sprite. If restoration fails, the firmware restarts.

The released sprite represents approximately 75 KiB of pixel storage. This is not a measured guarantee of additional contiguous TLS heap.

## Bounded media processing

Downloads use a static 1024-byte transfer buffer. MJPEG frames have a 24,000-byte buffer cap. Index scratch arrays are static to reduce stack pressure. Photo rendering validates BMP dimensions and file length before reading rows.

## Measurement procedure

Capture ESP.getFreeHeap() and heap_caps_get_largest_free_block(MALLOC_CAP_8BIT) before synchronization, after sprite release and after restoration. Repeat with the same media, network and firmware. Record download completion, failures and minimum heap. No controlled V2 benchmark is claimed here.

---

*Reference: PEACH Professional Edition V2 firmware. Documentation is based on source inspection and prototype development history; V2 hardware validation is pending.*
