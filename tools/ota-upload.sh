#!/usr/bin/env bash
# Upload the release tools/ota-release.sh made to pull-web and check what it then serves.
#
#   tools/ota-upload.sh [channel]     # default channel: shotstopper (serves it at /shotstopper/)
#
# pull-web is UPDATE_HOST from the git-ignored secrets.h (http://host:port). The upload key is read
# from ~/.config/pull-ota/pull-web-<host>-<port>.key (or OTA_UPLOAD_KEY) and passed in a temporary
# header file, so it never shows on a command line.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
OUT="$ROOT/build-out/ota/shotstopper"
CHANNEL="${1:-shotstopper}"
HOST="$(sed -n 's/^#define UPDATE_HOST "\(.*\)"$/\1/p' "$ROOT/examples/shotStopper/secrets.h" 2>/dev/null || true)"
[[ "$HOST" == http://* ]] || { echo "UPDATE_HOST in secrets.h is not a pull-web http://host:port" >&2; exit 1; }
HP="${HOST#http://}"
KEY="${OTA_UPLOAD_KEY:-$HOME/.config/pull-ota/pull-web-${HP%%:*}-${HP##*:}.key}"
[ -r "$KEY" ] || { echo "no upload key at $KEY" >&2; exit 1; }
[ -r "$OUT/manifest.json" ] || { echo "no $OUT/manifest.json, run tools/ota-release.sh first" >&2; exit 1; }
FILE="$(sed -n 's/^  "file": "\(.*\)",$/\1/p' "$OUT/manifest.json")"
SHA="$(sed -n 's/^  "sha256": "\(.*\)",$/\1/p' "$OUT/manifest.json")"
[ -r "$OUT/$FILE" ] || { echo "no $OUT/$FILE" >&2; exit 1; }

HDR="$(mktemp)"; trap 'rm -f "$HDR"' EXIT
chmod 600 "$HDR"
printf 'Authorization: Bearer %s\n' "$(tr -d '\r\n' < "$KEY")" > "$HDR"
cd "$OUT"
curl -sS --fail-with-body -H @"$HDR" -F manifest=@manifest.json -F image=@"$FILE" \
  "$HOST/api/v1/firmware?channel=$CHANNEL"; echo
rm -f "$HDR"

# What a device gets now, at exactly its URLs (only for the channel served at /shotstopper/)
[ "$CHANNEL" = shotstopper ] || exit 0
curl -fsS "$HOST/shotstopper/manifest.json" | cmp -s - manifest.json \
  || { echo "pull-web serves a different manifest" >&2; exit 1; }
[ "$(curl -fsS "$HOST/shotstopper/$FILE" | sha256sum | cut -d' ' -f1)" = "$SHA" ] \
  || { echo "pull-web serves a different image" >&2; exit 1; }
echo "served: $HOST/shotstopper/manifest.json and $FILE (sha256 matches)"
