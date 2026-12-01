# About this fork

Fork of [tatemazer/AcaiaArduinoBLE](https://github.com/tatemazer/AcaiaArduinoBLE) for a
ShotStopper V3 (ESP32-S3) on a La Marzocco Linea Micra with a Bookoo Themis Mini. It adds BLE shot
telemetry for a display hub and fixes bugs found while bench-testing it. Everything is on `main`;
upstream changes are merged in from `upstream/main`.

## BLE telemetry

All characteristics are in the existing service `0x0FFE`. `0xFF11` (goal weight, read/write) is
unchanged, so apps that only use it keep working. The new ones are read + notify, and notify only
on state changes. The one exception is the weight curve `0xFF1A` (below), which notifies per scale
sample.

| UUID | Type | Meaning |
|---|---|---|
| `0xFF12` | uint8 | Status: 0 idle, 1 brewing, 2 latched (safe to release the paddle), 3 stopped (`0xFF13` valid), 4 completed (`0xFF14` valid) |
| `0xFF13` | uint16 LE | Extraction time in 0.1 s, written when the shot ends |
| `0xFF14` | uint16 LE | Final yield in 0.1 g, measured `DRIP_DELAY_S` (3 s) after every shot end; `0xFFFF` if the scale disconnected first |
| `0xFF15` | uint8 | Bit 0 scale connected, bit 1 ready to stop at weight (from 3.3.5: set once the first weight arrives, not at the connect) |
| `0xFF16` | uint8, read/write/notify | Manual next shot: `1` = the next shot is not stopped (no latch, no weight or max-time stop; the paddle ends it), `0` = normal. RAM only, `0` after boot; other values are stored as `0`. Read at shot start, so a write during a shot applies to the next one. Reset to `0` when the manual shot ends, unless it was written during that shot |

ArduinoBLE turns `"0xFFxx"` into the 128-bit UUID `00000000-0000-0000-0000-00000000ffxx`, as it
always did for `0xFF11`; match characteristics by their last four hex digits.

A flush gives status 1, 3, 4; a full shot 1, 2, 3, 4 (2 about 3 s after the start). A manual shot gives 1, 3, 4 and still reports time and yield; it never teaches the offset. Up to two
clients can be connected at the same time (for example a display plus the companion app).

### `0xFF1A` weight curve (notify only, 6 bytes, little endian, since build 6)

| Bytes | Field | Meaning |
|---|---|---|
| 0–1 | `seq` uint16 | Sample index since the run started: 0, 1, 2, … It counts every scale sample, also the ones whose notify was dropped, so gaps show what a client missed |
| 2–3 | `t` uint16 | Time since the run started in 0.1 s (`shot.shotTimer`, the clock the stop uses; it keeps running through the drip) |
| 4–5 | `w` int16 | Weight in 0.1 g as the scale reports it, signed: readings before the tare takes effect and negative ones come through unchanged |

One notify per scale sample (the Bookoo Themis Mini sends 10 per second), from the run's start
until `0xFF14` is written, so the 3 s drip after the stop is included. Every run that sets status 1
produces one: paddle shots, hub shots and manual shots (`0xFF16`). The ShotStopper cannot tell a
paddle flush from a shot at its start, so a paddle flush gives a short curve too (status never 2,
`0xFF13` under 3 s). Hub flush, detergent and water runs give none. A new run restarts `seq` at 0.

- The first one or two samples can still show the pre-tare weight (the tare is sent at the start).
- If the scale disconnects mid-run, the curve stops and `0xFF14` reads `0xFFFF`.
- A client that connects mid-run gets the rest; `seq` shows where it joined.

**The stop comes first.** A sample is sent in the same `loop()` pass it arrives in, after the stop
decision, and only while more than half of the BLE controller's send buffers are free; otherwise it
is dropped. A slow or vanished client can therefore never block `loop()` and delay the stop (without
this check a notify waits for a free buffer). The serial log prints `curve: N samples, M dropped`
at each run's end and the controller's buffer count at boot.

Stop timing, build 5 (no curve) against build 6 (curve subscribed). Goal 36 g, Bookoo Themis Mini.

| | Build 5 | Build 6 |
|---|---|---|
| Sample that crosses the predicted end → `OUT` low (serial log, bench, 7 stops) | 0–1 ms | pending |
| Micra coffee shot, paddle, final yield | 35.8 g (26.9 s) | pending |
| Micra coffee shot, hub-started, final yield | 36.2 g (27.5 s) | pending |
| Hub shot, water through an empty basket (about 7 g/s) | not measured | stop in the same pass as the sample that crossed (`0xFF1A` seq 57, t 5.8 s, 34.8 g; `0xFF13` 5.8 s), final 38.0 g; 87 of 87 samples received |
| Hub shot, client radio cut mid-shot (no disconnect) | not tested | not tested: a Linux client times out after 0.42 s (about 4 samples), too short to fill the buffers; worth testing with a phone |

A water shot that stops by weight also teaches the offset (here about +2 g, from the fast flow), so
the next coffee shot stops short unless its goal is raised by the same amount once.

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
- **no scale**: shot only; the scale is not connected or not ready (`0xFF15` bit 1), or (from
  3.3.5) no weight arrived in the last second

**Scale link (3.3.5).** Up to 3.3.4 a scale that connected but never sent a weight (switched off
during the connect, or a link that stayed up without data) counted as connected until the next
power-on: the 5 s packet timeout only started with the first weight, and the scale's disconnect
event was ignored. A hub shot was accepted and ended about 2 s in, when the failed tare write
marked the scale gone and the reconnect ran before the stop. From 3.3.5 the timeout runs from the
connect, the stop comes before the reconnect, `0xFF15` bit 1 waits for a weight, and a hub shot
needs a weight from the last second.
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

## Updates over Wi-Fi

The ShotStopper updates itself, without the hub. At every power-on, a background task joins Wi-Fi
and fetches `https://<update host>/shotstopper/manifest.json`, falling back to plain
HTTP if HTTPS fails or memory is short. If the signed manifest names a higher build, the task
writes the image into the unused app slot and turns Wi-Fi off again. Nothing restarts: the next
power-on runs the new build. All of this happens during the Micra's warm-up.

- **The machine wins.** A paddle shot, a hub run or the paddle input reading on aborts a running
  check or download. The next power-on tries again.
- **Power cuts are safe.** A half-written slot is never selected, and the running slot is never
  written.
- **Rollback:** a new build is kept once `loop()` has run for 5 s (up to 3.3.5: also only once
  its first update check had finished, so a restart during that check rolled a good build back;
  3.3.5 was blocked that way on 2026-12-01). A build that crashes or hangs before that is replaced by
  the previous one at the next boot. A rolled-back build is blocked (`0xFF19`) and never installed
  again; publish a higher build instead.
- **Wi-Fi off without a crash (3.3.8):** up to 3.3.7 the check crashed now and then as it turned Wi-Fi
  off: a server connection kept open for reuse was still closing when the address was released, and
  lwIP freed one of its buffers twice (core dump read over `0xFF1B`). Connections are no longer
  reused, and Wi-Fi goes off a second after the last one closed.
- **Crash guard:** if the check itself crashed at the last boot, that power-on skips the check.
- **Signed images:** the manifest is checked with an ECDSA P-256 key compiled into the firmware
  (`ota.h`). TLS pins only the Let's Encrypt roots (ISRG Root X1 and X2). The signature, not the
  connection, is what makes an image trusted, so HTTP, DNS or the server cannot get foreign code
  onto the device.

### Wi-Fi setup (Improv)

The credentials are stored in NVS (namespace `wifi`). They survive updates and flashes done with
`FLASH.md`. They are set with [Improv Wi-Fi](https://www.improv-wifi.com), and the device tests
them before saving:

- **Serial:** over the USB port, any time, from a browser page that speaks Improv Serial (Chrome,
  Chromium or Edge). Use `tools/improv.html` (also served as
  `https://<update host>/shotstopper/improv.html`), opened directly or from a file:
  - improv-wifi.com's own serial button is broken since `@improv-wifi/serial-sdk` 3.0.1: the page
    loads the library via `@3`, unpkg redirects that to `@3.0.1`, the launch button gets defined
    twice and the dialog never opens. `tools/improv.html` loads the exact version.
  - ESPHome Web resets the chip before its Wi-Fi dialog; the S3's built-in USB disappears during
    the reset, and the page then writes to a dead port.
  - If Chromium reports "The device has been lost" right after connecting, a serial tool (pyserial)
    left the port at `min = 0`; Chromium keeps it and takes an empty read as a lost device. Fix
    with `stty -F /dev/ttyACM0 min 1 time 0`, or replug the board.
- **BLE:** only in the first 10 minutes after power-on, so switching the Micra on serves as the
  "I'm here" confirmation. improv-wifi.com, "Improv via BLE", in Chrome on Android or a Mac. On
  Linux, Chromium needs `chrome://flags/#enable-experimental-web-platform-features`. iOS browsers
  have no Web Bluetooth; use a Web Bluetooth browser app such as Bluefy (tested on an iPhone up to
  the credentials form).

Opening the USB serial port with DTR low and RTS high resets the S3 (that's its reset line). Serial
tools that lower DTR before RTS on open, such as pyserial with `dtr=False`, reset the board.

Improv requires its service and its service data (`0x4677`) in the advertisement itself, so the
name `shotStopper` and `0x0FFE` moved to the scan response. Active scanners, such as the hub and
phones, still match on either.

### `0xFF19` update status (read + notify, 24 bytes, little endian)

Builds are computed from the version: `(major*1000 + minor)*1000 + patch`, so 3.3.2 is 3003002
(the hub uses the same rule). Up to 3.3.1 they were counted by hand (up to 7).

| Bytes | Field | Values |
|---|---|---|
| 0–3 | running build | from `FW_VERSION` in `version.h` |
| 4–7 | staged build | starts with the next power-on, `0` = none |
| 8–11 | blocked build | rolled back once, never installed again, `0` = none |
| 12 | state | `0` not run, `1` checking, `2` downloading, `3` staged, `4` up to date, `5` no Wi-Fi set, `6` Wi-Fi failed, `7` server unreachable, `8` bad or unsigned manifest, `9` download failed, `10` aborted (machine in use), `11` skipped: low memory, `12` skipped: the last check crashed |
| 13 | progress | download in %, `0`–`100` |
| 14 | flags | bit 0 Wi-Fi set, bit 1 the last manifest came over HTTPS, bit 2 BLE Wi-Fi setup open, bit 3 the last check used the fallback host (3.3.3 only, `0` from 3.3.4) |
| 15 | boot info (from 3.3.6) | low 4 bits: why this boot happened (`esp_reset_reason`: 1 power-on, 3 software, 4 panic, 5 interrupt watchdog, 6 task watchdog, 7 other watchdog, 9 brownout, ...); high 4 bits: the step the previous boot's update check was in when it ended, if it did not finish (1 started, 2 Wi-Fi joined, 3 manifest read, 4 signature checked, 5 downloading, 6 turning Wi-Fi off; 0 = finished or not run) |
| 16–19 | free heap | bytes, now |
| 20–23 | min free heap | bytes, lowest since boot |

The status notifies when bytes 0–15 change. The heap bytes are refreshed only then, so the min
free heap covers everything up to the last state change (a check or download included).

### `0xFF1B` last crash (read only, 104 bytes, little endian, from 3.3.7)

The chip saves a core dump to its `coredump` partition at every panic or watchdog reset. At boot
the firmware reads its summary into `0xFF1B`; a newer crash replaces it.

| Bytes | Field |
|---|---|
| 0 | `1` a crash is saved, `0` none |
| 1 | backtrace depth (up to 16) |
| 2 | `1` the backtrace is corrupted |
| 4–7 | program counter of the exception |
| 8–11 | Xtensa exception cause (`EXCCAUSE`) |
| 12–15 | faulting address (`EXCVADDR`) |
| 16–31 | task name |
| 32–39 | first 8 hex characters of the crashing build's ELF SHA-256 (`esptool image_info` / the `.elf`) |
| 40–103 | backtrace program counters |

Decode with `xtensa-esp32s3-elf-addr2line -pfiaC -e shotStopper.elf <pc> <bt...>` and the ELF of
that build (`build-out/dist/shotStopper.elf`; keep the ELF of every published release).

### Update host

The host name is not in the repo. Copy `examples/shotStopper/secrets.example.h` to `secrets.h`
(git-ignored) and set `UPDATE_HOST`: `updates.example.com` (HTTPS, plain HTTP as fallback) or
`http://192.168.1.10:8091` (plain HTTP only, for a server on the LAN; a port is allowed in both).
It is compiled in; the boot log shows it. From 3.3.3 the ShotStopper uses pull-web on the LAN (3.3.3 also had the old host as a fallback,
asked only when pull-web gave no answer at all; 3.3.4 dropped it after 3.3.3 had reached pull-web
without it); up to 3.3.1 it used a separate HTTPS host. A build without `secrets.h` works but never checks for updates (`0xFF19` state stays
`0`), and `tools/ota-release.sh` refuses to package it. CI builds have no `secrets.h`.

### Server layout and releasing

```
<update host>/shotstopper/manifest.json
<update host>/shotstopper/shotstopper-<version>.bin
```

```json
{ "product": "shotstopper", "version": "3.3.1", "build": 7,
  "file": "shotstopper-3.3.1.bin", "size": 1205824, "sha256": "<hex>", "sig": "<hex DER>" }
```

`sig` is an ECDSA P-256 / SHA-256 signature over `product|build|version|file|size|sha256`, with
the values exactly as in the manifest. To release:

1. Raise `FW_VERSION` (3.3.2, 3.3.3, …, counting on from upstream's 3.3.0) in
   `examples/shotStopper/version.h`, then commit. The build follows from it; nothing else to
   count. Every image published is a new version, plain `x.y.z`: channels on the server tell test
   from release apart, not suffixes. The device refuses a manifest whose `build` is not the one
   its `version` gives.
2. Run `tools/build.sh release`.
3. Run `tools/ota-release.sh`. It needs the private key, by default at
   `~/.config/pull-ota/shotstopper-ota.key.pem`. It writes `build-out/ota/shotstopper/`.
4. Run `tools/ota-upload.sh`. It uploads manifest and image to pull-web's `shotstopper` channel
   (`POST /api/v1/firmware`, with the upload key from `~/.config/pull-ota/`), and pull-web checks
   size, hash and signature before it serves them. The script then fetches both at the device's
   URLs and compares them with the release. Up to 3.3.3 the files were copied to a static host
   instead (the image first, the manifest last).

Images are named by version (`shotstopper-3.3.1.bin`). Earlier ones were `shotstopper-<build>.bin`
(builds 2–5) and `shotstopper-3.3.0-pull.6.bin` (build 6, versions `3.3.0-pull.N`). The device only
follows the manifest's `file`, and compares only `build`.

**From 3.3.1 (build 7) to 3.3.3, once** (3.3.2 was never installed). 3.3.1 stores the staged
build in 16 bits, so it keeps 3003003 as 53883. 3.3.3 recognizes that as itself at its first boot, keeps its own state in 32-bit
keys, and removes the old key once it is marked valid. If 3.3.3 were rolled back to 3.3.1, 3.3.1 could not block it
(its 16-bit block never matches) and would install it again at each power-on; publish a fixed
release in that case. From 3.3.3 on, blocking works with the full build. 3.3.4 no longer reads the
16-bit keys and ignores what 3.3.1 left there, so a device still on 3.3.1 can also update to it
directly.

## Fixes compared to upstream main

- ArduinoBLE (vendored in `vendor/ArduinoBLE`, 2.0.1): on ESP32, two HCI packets sent back to back
  were merged and the second one dropped. This lost notifications and scale commands, including
  the tare at shot start.
- ArduinoBLE: notifications and indications went to every connection, including the scale's (we are
  its central and it never subscribed); they now go only to the clients connected to us. Pending
  send buffers are counted per connection, so a client that vanishes frees what its link held at
  the disconnect; before, the count only came down with completed-packet reports. `HCI.aclPacketsFree()`
  and `HCI.aclPacketsMax()` let the sketch drop a notify instead of waiting (used by `0xFF1A`).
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

Use the command in `FLASH.md`. The partition table is `min_spiffs` (two 1.9 MB app slots for
updates over Wi-Fi). It keeps NVS at the same place, so the first flash with it (which includes
`partitions.bin`) keeps the goal weight and offset. After that, updates come over Wi-Fi. Do not erase the chip and do not flash a merged image: both wipe the
NVS partition with the stored goal weight and offset. The prebuilt upstream binaries and
`flash.bat` were removed from this fork; they were ESP32-C3 images.
