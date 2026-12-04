<!-- PEACH Embedded Interactive Platform | Professional Edition V2 -->

# Future Improvements

The following are proposed enhancements, not implemented features.

| Priority | Improvement | Acceptance criterion |
|---|---|---|
| P0 | SD reliability investigation | Repeatable transfer and power-cycle tests without filesystem corruption |
| P0 | Public configuration separation | No personal URL, PIN or credentials in tracked source |
| P0 | TLS certificate validation | Reject invalid server certificates and complete valid HTTPS transfers |
| P1 | Reproducible builds | Pin ESP32 core and library versions; automated compilation |
| P1 | Modular firmware | Separate display, input, storage, network and application modules with regression tests |
| P1 | Cache integrity | Validate checksums and test recovery after interrupted replacement |
| P1 | Nonblocking media synchronization | Responsive navigation during downloads with safe cancellation |
| P2 | Hardware enclosure | Verified CAD dimensions, accessible touch panel and serviceable storage |
| P2 | Performance characterization | Document heap, frame timing, transfer speed and power consumption under repeatable conditions |

## Release validation

Before tagging a public release, verify all screens, touch gestures, RTC fallback, motion controls, offline media, add/update/delete synchronization, cancellation and recovery. Use neutral demonstration media and a separate public repository. Document known limitations rather than presenting planned work as completed.

---

*Reference: PEACH Professional Edition V2 firmware. Documentation is based on source inspection and prototype development history; V2 hardware validation is pending.*
