#!/usr/bin/env bash
# Reproducible ShotStopper firmware build, used locally and by CI.
#
#   tools/build.sh [profile]      profile from examples/shotStopper/sketch.yaml (default: release)
#
# Needs arduino-cli. Puts the flashable files, FLASH.md and SHA256SUMS into build-out/dist/.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
PROFILE="${1:-release}"
SKETCH="$ROOT/examples/shotStopper"
OUT="${OUT:-$ROOT/build-out}"
DIST="$OUT/dist"

echo "== building profile '$PROFILE'"
rm -rf "$DIST"
mkdir -p "$DIST"
arduino-cli compile --profile "$PROFILE" --warnings default \
  --build-path "$OUT/build" --output-dir "$OUT/bin" "$SKETCH"

PLATFORM_PATH="$(arduino-cli compile --profile "$PROFILE" --show-properties "$SKETCH" \
  | sed -n 's/^runtime\.platform\.path=//p')"
cp "$OUT/bin/shotStopper.ino.bootloader.bin" "$DIST/bootloader.bin"
cp "$OUT/bin/shotStopper.ino.partitions.bin" "$DIST/partitions.bin"
cp "$PLATFORM_PATH/tools/partitions/boot_app0.bin" "$DIST/boot_app0.bin"
cp "$OUT/bin/shotStopper.ino.bin" "$DIST/shotStopper.bin"
cp "$OUT/bin/shotStopper.ino.elf" "$DIST/shotStopper.elf"
# The merged image is deliberately not shipped: it covers the NVS partition with 0xFF and would
# wipe the stored goal weight and offset.

VERSION="$(git -C "$ROOT" describe --tags --always --dirty 2>/dev/null || echo unknown)"
(cd "$DIST" && sha256sum *.bin *.elf > SHA256SUMS)
cat > "$DIST/FLASH.md" <<EOF
# ShotStopper firmware $VERSION (profile: $PROFILE)

ESP32-S3 ShotStopper V3. Flash with esptool (v4.8+ / v5); the port is usually /dev/ttyACM0.

\`\`\`sh
sha256sum -c SHA256SUMS
esptool --chip esp32s3 --port /dev/ttyACM0 --baud 921600 --before default-reset --after hard-reset \\
  write-flash -z --flash-mode keep --flash-freq keep --flash-size keep \\
  0x0     bootloader.bin \\
  0x8000  partitions.bin \\
  0xe000  boot_app0.bin \\
  0x10000 shotStopper.bin
\`\`\`

Do not erase the flash first: NVS (0x9000-0xDFFF) holds the goal weight and the learned offset and
is left untouched by the command above. If the board does not enter download mode, hold B while
plugging in USB, then press R after flashing.

\`\`\`
$(cat "$DIST/SHA256SUMS")
\`\`\`
EOF
echo "== done: $DIST"
ls -l "$DIST"
