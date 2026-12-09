#!/usr/bin/env bash
# Build the NM-CYD-C5 + add-on radio firmware (NRF24, CC1101, PN532, GPS).
#
# Usage: scripts/build_nm_cyd_c5_rf.sh [idf.py args...]
#   With no arguments it runs "build". Pass e.g. "reconfigure" or
#   "-p /dev/cu.usbserial-XXXX app-flash" to run something else in the same
#   build directory.
#
# Needs an ESP-IDF v6.1 environment. Either export it first, or set
# IDF_DIR to the install (default: ~/esp/esp-idf-v6.1).
#
# Output: local_builds/NM-CYD-C5_RF/ with bootloader.bin, partitions.bin,
# firmware.bin, and a single merged image for flashing at offset 0x0.
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BASE_CFG="$ROOT/configs/sdkconfig.NM-CYD-C5"
OVERLAY="$ROOT/configs/nm_cyd_c5_rf.overlay"
BUILD_DIR="$ROOT/build/nm_cyd_c5_rf"
OUT_DIR="$ROOT/local_builds/NM-CYD-C5_RF"

if ! command -v idf.py >/dev/null 2>&1; then
    # shellcheck disable=SC1091
    . "${IDF_DIR:-$HOME/esp/esp-idf-v6.1}/export.sh" >/dev/null
fi

mkdir -p "$BUILD_DIR"
DEFAULTS="$BUILD_DIR/sdkconfig.defaults"
NEW_DEFAULTS="$BUILD_DIR/sdkconfig.defaults.new"
# Base first, overlay last: for a symbol set twice, the last assignment wins.
# The two "is not set" lines mirror what the project's CI appends.
{
    cat "$BASE_CFG"
    printf '\n# CONFIG_FATFS_USE_DYN_BUFFERS is not set\n'
    printf '# CONFIG_ESP_GDBSTUB_ENABLED is not set\n\n'
    cat "$OVERLAY"
} > "$NEW_DEFAULTS"

# A stale sdkconfig would shadow the defaults, so regenerate it whenever the
# defaults changed. When they did not, keep it: that keeps rebuilds incremental.
if [ ! -f "$DEFAULTS" ] || ! cmp -s "$NEW_DEFAULTS" "$DEFAULTS"; then
    mv "$NEW_DEFAULTS" "$DEFAULTS"
    rm -f "$BUILD_DIR/sdkconfig"
else
    rm -f "$NEW_DEFAULTS"
fi

cd "$ROOT"
export IDF_TARGET=esp32c5
[ "$#" -gt 0 ] || set -- build
idf.py -B "$BUILD_DIR" \
    -D SDKCONFIG="$BUILD_DIR/sdkconfig" \
    -D SDKCONFIG_DEFAULTS="$DEFAULTS" \
    "$@"

# Only collect artifacts after a build.
case " $* " in *" build "*) ;; *) exit 0 ;; esac

mkdir -p "$OUT_DIR"
cp "$BUILD_DIR/bootloader/bootloader.bin" "$OUT_DIR/bootloader.bin"
cp "$BUILD_DIR/partition_table/partition-table.bin" "$OUT_DIR/partitions.bin"
APP_BIN="$(find "$BUILD_DIR" -maxdepth 1 -name '*.bin' | head -n 1)"
cp "$APP_BIN" "$OUT_DIR/firmware.bin"

# flash_args holds the exact offsets and flash settings this build used.
(cd "$BUILD_DIR" && python -m esptool --chip esp32c5 merge-bin \
    -o "$OUT_DIR/NM-CYD-C5_RF_merged.bin" @flash_args)

echo
echo "Built: $OUT_DIR"
ls -l "$OUT_DIR"
