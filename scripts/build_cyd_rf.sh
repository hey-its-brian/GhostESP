#!/usr/bin/env bash
# Build the CYD + add-on radio firmware (NRF24, CC1101, IR, PN532, GPS).
#
# Usage: scripts/build_cyd_rf.sh [BASE]
#   BASE is the stock CYD config the overlay is applied to. It decides the
#   display driver settings only. One of:
#     CYDDualUSB (default), CYDMicroUSB, CYD2432S028R
#
# Needs an ESP-IDF v6.1 environment. Either export it first, or set
# IDF_DIR to the install (default: ~/esp/esp-idf-v6.1).
#
# Output: local_builds/CYD_RF_<BASE>/ with bootloader.bin, partitions.bin,
# firmware.bin, and a single merged image for flashing at offset 0x0.
set -euo pipefail

BASE="${1:-CYDDualUSB}"
ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BASE_CFG="$ROOT/configs/sdkconfig.$BASE"
OVERLAY="$ROOT/configs/cyd_rf.overlay"
BUILD_DIR="$ROOT/build/cyd_rf_$BASE"
OUT_DIR="$ROOT/local_builds/CYD_RF_$BASE"

[ -f "$BASE_CFG" ] || { echo "No such base config: $BASE_CFG" >&2; exit 1; }

if ! command -v idf.py >/dev/null 2>&1; then
    # shellcheck disable=SC1091
    . "${IDF_DIR:-$HOME/esp/esp-idf-v6.1}/export.sh" >/dev/null
fi

mkdir -p "$BUILD_DIR"
DEFAULTS="$BUILD_DIR/sdkconfig.defaults"
# Base first, overlay last: for a symbol set twice, the last assignment wins.
# The two "is not set" lines mirror what the project's CI appends.
{
    cat "$BASE_CFG"
    printf '\n# CONFIG_FATFS_USE_DYN_BUFFERS is not set\n'
    printf '# CONFIG_ESP_GDBSTUB_ENABLED is not set\n\n'
    cat "$OVERLAY"
} > "$DEFAULTS"

# A stale sdkconfig would shadow the defaults, so always regenerate it.
rm -f "$BUILD_DIR/sdkconfig"

cd "$ROOT"
export IDF_TARGET=esp32
idf.py -B "$BUILD_DIR" \
    -D SDKCONFIG="$BUILD_DIR/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="$DEFAULTS" \
    build

mkdir -p "$OUT_DIR"
cp "$BUILD_DIR/bootloader/bootloader.bin" "$OUT_DIR/bootloader.bin"
cp "$BUILD_DIR/partition_table/partition-table.bin" "$OUT_DIR/partitions.bin"
APP_BIN="$(find "$BUILD_DIR" -maxdepth 1 -name '*.bin' | head -n 1)"
cp "$APP_BIN" "$OUT_DIR/firmware.bin"

# flasher_args.json holds the exact offsets and flash settings this build used.
(cd "$BUILD_DIR" && python -m esptool --chip esp32 merge-bin \
    -o "$OUT_DIR/CYD_RF_${BASE}_merged.bin" @flash_args)

echo
echo "Built: $OUT_DIR"
ls -l "$OUT_DIR"
