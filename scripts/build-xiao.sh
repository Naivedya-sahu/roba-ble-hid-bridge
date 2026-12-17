#!/usr/bin/env bash
# SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
# Run inside the Zephyr CI container; downloads stay in its ephemeral /tmp.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SDK=${BRIDGE_SDK_DIR:-/tmp/bridge-ncs-v2.9.3}
OUT=${BRIDGE_OUT:-$ROOT/delivery}
NCS=6961c01f95c2ec9f0f61870b68904bd398811f49
ZEPHYR=aa34a5632971262ce4002e73ed0fb09e9bd14808
mkdir -p "$OUT"
if [ ! -d "$SDK/.west" ]; then
  west init -m https://github.com/nrfconnect/sdk-nrf --mr v2.9.3 "$SDK"
  [ "$(git -C "$SDK/nrf" rev-parse HEAD)" = "$NCS" ]
  (cd "$SDK" && west update --narrow -o=--depth=1)
fi
[ "$(git -C "$SDK/nrf" rev-parse HEAD)" = "$NCS" ]
[ "$(git -C "$SDK/zephyr" rev-parse HEAD)" = "$ZEPHYR" ]
export ZEPHYR_BASE="$SDK/zephyr"
west build --sysbuild -p always -b xiao_ble/nrf52840/sense \
  -d "$ROOT/build" "$ROOT/firmware/m1-hogp" -- \
  -DDTC_OVERLAY_FILE="$ROOT/firmware/m1-hogp/boards/xiao_sense.overlay"
APP="$ROOT/build/m1-hogp/zephyr"
test -f "$APP/zephyr.uf2"
cp "$APP/zephyr.uf2" "$OUT/roba_xiao_btremote.uf2"
cp "$APP/.config" "$OUT/resolved.config"
cp "$APP/zephyr.dts" "$OUT/resolved.dts"
cp "$ROOT/build/partitions.yml" "$OUT/partitions.yml"
git -C "$ROOT" rev-parse HEAD > "$OUT/source-commit.txt"
(cd "$SDK" && west list -f '{name} {revision} {sha}') > "$OUT/dependencies.txt"
sha256sum "$OUT/roba_xiao_btremote.uf2" > "$OUT/SHA256.txt"
python3 "$ROOT/tests/parent/verify_image.py" "$OUT"
