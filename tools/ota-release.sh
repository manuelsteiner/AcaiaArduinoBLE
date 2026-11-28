#!/usr/bin/env bash
# Package a built firmware for over-the-air updates: signed manifest + image, ready to upload.
#
#   tools/build.sh release            # first, in the dev container
#   tools/ota-release.sh [key.pem]    # then, where the private key is (default below)
#
# Output: build-out/ota/shotstopper/{manifest.json, shotstopper-<version>.bin}
# Upload both into /shotstopper/ on the update host: the .bin first, the manifest last and moved
# into place, so a device never sees a manifest whose image is not there yet (the script prints
# the commands). Serve them with a Content-Length (plain static files do). See FORK.md,
# "Updates over Wi-Fi".
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KEY="${1:-$HOME/.config/pull-ota/shotstopper-ota.key.pem}"
BIN="$ROOT/build-out/dist/shotStopper.bin"
VERSION_H="$ROOT/examples/shotStopper/version.h"
SECRETS_H="$ROOT/examples/shotStopper/secrets.h"
OUT="$ROOT/build-out/ota/shotstopper"
PRODUCT=shotstopper

[ -r "$KEY" ] || { echo "no private key at $KEY" >&2; exit 1; }
[ -r "$BIN" ] || { echo "no $BIN, run tools/build.sh release first" >&2; exit 1; }
[ "$VERSION_H" -ot "$BIN" ] || { echo "version.h is newer than the build, rebuild first" >&2; exit 1; }

VERSION="$(sed -n 's/^#define FW_VERSION "\(.*\)"$/\1/p' "$VERSION_H")"
# The build follows from the version, as in version.h and on the hub:
# (major*1000 + minor)*1000 + patch, each part 0-999
[[ "$VERSION" =~ ^([0-9]{1,3})\.([0-9]{1,3})\.([0-9]{1,3})$ ]] \
  || { echo "FW_VERSION '$VERSION' is not x.y.z (each part 0-999)" >&2; exit 1; }
BUILD=$(( (10#${BASH_REMATCH[1]} * 1000 + 10#${BASH_REMATCH[2]}) * 1000 + 10#${BASH_REMATCH[3]} ))
# The image must carry the same version (the firmware prints it; this catches a stale build)
grep -qaF "$VERSION" "$BIN" || { echo "$BIN does not contain version $VERSION" >&2; exit 1; }
# An image without the update host would install and then never update again (USB only)
HOST="$(sed -n 's/^#define UPDATE_HOST "\(.*\)"$/\1/p' "$SECRETS_H" 2>/dev/null || true)"
[ -n "$HOST" ] || { echo "no UPDATE_HOST in $SECRETS_H (see secrets.example.h)" >&2; exit 1; }
[ "$SECRETS_H" -ot "$BIN" ] || { echo "secrets.h is newer than the build, rebuild first" >&2; exit 1; }
grep -qaF "$HOST" "$BIN" || { echo "$BIN was built without update host $HOST" >&2; exit 1; }
FALLBACK="$(sed -n 's/^#define UPDATE_FALLBACK_HOST "\(.*\)"$/\1/p' "$SECRETS_H" 2>/dev/null || true)"
[ -z "$FALLBACK" ] || grep -qaF "$FALLBACK" "$BIN" || { echo "$BIN was built without fallback host $FALLBACK" >&2; exit 1; }

FILE="$PRODUCT-$VERSION.bin"   # the version string the hub shows; the firmware allows [A-Za-z0-9._-]
SIZE="$(stat -c %s "$BIN")"
SHA="$(sha256sum "$BIN" | cut -d' ' -f1)"
# Exactly what the firmware verifies: product|build|version|file|size|sha256
SIGNED="$PRODUCT|$BUILD|$VERSION|$FILE|$SIZE|$SHA"
SIG="$(printf '%s' "$SIGNED" | openssl dgst -sha256 -sign "$KEY" | od -An -v -tx1 | tr -d ' \n')"
# Check it with the public half, as the device will
printf '%s' "$SIGNED" | openssl dgst -sha256 -verify <(openssl ec -in "$KEY" -pubout 2>/dev/null) \
  -signature <(printf '%s' "$SIG" | xxd -r -p) >/dev/null

rm -rf "$OUT"
mkdir -p "$OUT"
cp "$BIN" "$OUT/$FILE"
cat > "$OUT/manifest.json" <<EOF
{
  "product": "$PRODUCT",
  "version": "$VERSION",
  "build": $BUILD,
  "file": "$FILE",
  "size": $SIZE,
  "sha256": "$SHA",
  "sig": "$SIG"
}
EOF
echo "$VERSION, $SIZE bytes, signature verified"
DEST="${OTA_DEST:-root@web.lan:/opt/service-deployment/pull-updates/shotstopper}"
cat <<EOF
upload (the .bin first, then the manifest via /tmp and mv):
  cd $OUT
  scp $FILE ${DEST%%:*}:${DEST#*:}/
  scp manifest.json ${DEST%%:*}:/tmp/manifest.json
  ssh ${DEST%%:*} 'mv /tmp/manifest.json ${DEST#*:}/manifest.json'
EOF
