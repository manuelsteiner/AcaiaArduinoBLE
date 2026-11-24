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

## Remote runs (start from the hub)

The hub can start shots, flushes and backflushes over BLE. The paddle works exactly as before. This
assumes a latching brew switch (`MOMENTARY false`, `REEDSWITCH false`) with `OUT` wired across it;
in other builds every remote start is refused with "bad arguments".

### `0xFF17` command (write, exactly 4 bytes: `op, a, b, c`)

| `op` | Meaning | Arguments |
|---|---|---|
| `1` | Shot, stopped at the goal weight from `0xFF11` | ignored |
| `2` | Stop the hub's run (never a paddle run) | ignored; any length is accepted |
| `3` | Flush | `a` = seconds on, 1–15 |
| `4` | Detergent backflush | `a` = s on (1–15), `b` = s off (1–30), `c` = cycles (1–10) |
| `5` | Water backflush | as `4` |

The limits are enforced on the ShotStopper. A value outside them, an unknown `op` or a write that
is not exactly 4 bytes is refused, never clamped. Unused arguments are ignored. A backflush runs
`a` s on, `b` s off, `c` times, and ends after the last "on" phase (no trailing pause). Phases run
on `millis()` deadlines in `loop()`, without a scale; a phase can end late by however long a scale
scan or connect blocks `loop()`, never early.

A start is refused when:
- **busy**: a run is active (hub run or tracked paddle shot), or a hub run has just ended and the paddle has
  not yet read open for the debounce window (31 × 5 ms)
- **paddle on**: the paddle input reads on (plain `digitalRead`, no scale needed)
- **no scale**: shot only; the scale is not connected or not ready (`0xFF15` bit 1)
- **manual armed**: shot only; `0xFF16` is `1`
- **bad arguments**: as above

A hub shot goes through the normal shot code: `OUT` high from second 0, tare and timer as for a
paddle shot, status 1, 3, 4 (no 2: it is latched from the start). The weight stop, losing the scale
or 50 s (on the clock) end it, and so does `op 2` (logged as "ShotEnded by remote stop"). It learns
the offset like a paddle shot stopped by weight.

While the hub owns a run, the paddle input is ignored, so moving the paddle never stops it. Because
`OUT` is across the switch, a paddle closed during a backflush pause does let water through; the
ShotStopper cannot prevent that. Every hub run ends on its own, whether or not the hub stays
connected. Afterwards the paddle logic resumes only once the input has read open for the debounce
window. If the paddle was left on, the Micra keeps brewing on it; `0xFF18` reports that as a paddle
run (source 1, kind 0), but the ShotStopper does not track it as a shot.

Only the last write is seen if two arrive before `loop()` reads them. Send one command and wait
for the `0xFF18` counter to change before the next.

### `0xFF18` run state (read + notify on change, 7 bytes)

| Byte | Field | Values |
|---|---|---|
| 0 | source | `0` none, `1` paddle, `2` hub |
| 1 | kind | `0` none (or a paddle run that is not yet a shot), else `1` shot, `3` flush, `4` detergent backflush, `5` water backflush (the `op` that started it) |
| 2 | phase | `0` idle, `1` water on, `2` pause |
| 3 | cycle | current cycle, from 1 (flush: 1; shot: 0) |
| 4 | cycles | total cycles (flush: 1; shot: 0) |
| 5 | last refusal | `0` none, `1` busy, `2` paddle on, `3` no scale, `4` manual armed, `5` bad arguments |
| 6 | command counter | +1 for every `0xFF17` write, accepted or refused (wraps at 255) |

The last refusal is reset to `0` by the next accepted command. The counter makes every command
produce a notification, so the hub sees a repeated refusal too. Paddle runs appear as source `1`,
phase `1`, and only while the scale is connected (without a scale the ShotStopper does not follow
the paddle). Their kind is `0` until the shot latches (`0xFF12` status 2, after 3 s), then `1`, so a
paddle flush under 3 s never shows as a shot. A manual paddle shot (`0xFF16`) never latches and
stays kind `0`.

The serial log shows every command, refusal and phase change, and `paddle input on/open` whenever
the input changes while the hub owns the machine (this shows whether `IN` follows `OUT`).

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
