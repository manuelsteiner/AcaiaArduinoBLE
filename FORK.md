# About this fork

Fork of [tatemazer/AcaiaArduinoBLE](https://github.com/tatemazer/AcaiaArduinoBLE) for a
ShotStopper V3 (ESP32-S3) on a La Marzocco Linea Micra with a Bookoo Themis Mini. It adds BLE shot
telemetry for a display hub and fixes bugs found while bench-testing it. Everything is on `main`;
upstream changes are merged in from `upstream/main`.

## BLE telemetry

All characteristics are in the existing service `0x0FFE`. `0xFF11` (goal weight, read/write) is
unchanged, so apps that only use it keep working. The new ones are read + notify, and notify only
on state changes, never per weight sample.

| UUID | Type | Meaning |
|---|---|---|
| `0xFF12` | uint8 | Status: 0 idle, 1 brewing, 2 latched (safe to release the paddle), 3 stopped (`0xFF13` valid), 4 completed (`0xFF14` valid) |
| `0xFF13` | uint16 LE | Extraction time in 0.1 s, written when the shot ends |
| `0xFF14` | uint16 LE | Final yield in 0.1 g, measured `DRIP_DELAY_S` (3 s) after every shot end; `0xFFFF` if the scale disconnected first |
| `0xFF15` | uint8 | Bit 0 scale connected, bit 1 ready to stop at weight |
| `0xFF16` | uint8, read/write/notify | Manual next shot: `1` = the next shot is not stopped (no latch, no weight or max-time stop; the paddle ends it), `0` = normal. RAM only, `0` after boot; other values are stored as `0`. Read at shot start, so a write during a shot applies to the next one. Reset to `0` when the manual shot ends, unless it was written during that shot |

ArduinoBLE turns `"0xFFxx"` into the 128-bit UUID `00000000-0000-0000-0000-00000000ffxx`, as it
always did for `0xFF11`; match characteristics by their last four hex digits.

A flush gives status 1, 3, 4; a full shot 1, 2, 3, 4 (2 about 3 s after the start). A manual shot gives 1, 3, 4 and still reports time and yield; it never teaches the offset. Up to two
clients can be connected at the same time (for example a display plus the companion app).

## Fixes compared to upstream main

- ArduinoBLE (vendored in `vendor/ArduinoBLE`, 2.0.1): on ESP32, two HCI packets sent back to back
  were merged and the second one dropped. This lost notifications and scale commands, including
  the tare at shot start.
- Losing the scale disconnected every BLE client, not just the scale.
- After a flush, the offset analysis stayed armed and could fire during the next shot, ending it
  early and learning a wrong offset. The offset is now only learned after a shot stopped by weight.
- The ShotStopper stopped advertising after the first client connected, so a second app could not
  connect.
- Bounds check on the shot arrays; the boot log prints the offset instead of the goal weight; the
  stored offset is rounded and clamped.
- PSRAM disabled in the build (the V3 modules have none).

## Build

```sh
tools/build.sh            # profile "release" from examples/shotStopper/sketch.yaml
```

Needs [arduino-cli](https://arduino.github.io/arduino-cli/); the esp32 core 3.3.3 is installed
automatically from the profile. Output: `build-out/dist/` with `bootloader.bin`, `partitions.bin`,
`boot_app0.bin`, `shotStopper.bin`, the ELF, `SHA256SUMS` and `FLASH.md` (the exact flash command).

Every push builds the firmware in GitHub Actions (artifact on the run). Pushing a tag `v*` also
publishes a release with the same files.

## Flash

Use the command in `FLASH.md`. Do not erase the chip and do not flash a merged image: both wipe the
NVS partition with the stored goal weight and offset. The prebuilt upstream binaries and
`flash.bat` were removed from this fork; they were ESP32-C3 images.
