#!/usr/bin/env bash
#
# Build the M0110 firmware for Framework's Control Board and sign it.
# Uses the board files and workspace of the zmk-config-fw-cb repo; run that
# repo's `scripts/build.sh --setup` once first.
#
# Env: FW_CB (that repo, by default cloned next to this one), BUILD_DIR.
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
# The main clone, also when this is one of its worktrees.
clone="$(dirname "$(git -C "$repo" rev-parse --path-format=absolute --git-common-dir)")"
fw="${FW_CB:-$(dirname "$clone")/zmk-config-fw-cb}"
ws="$fw/.zmk"
build="${BUILD_DIR:-$repo/build-cb}"

[ -d "$ws" ] || { echo "no workspace at $ws, see the README" >&2; exit 1; }

"$fw/scripts/build.sh" --patch
export PATH="$ws/.venv/bin:$PATH"
export ZEPHYR_TOOLCHAIN_VARIANT=gnuarmemb
GNUARMEMB_TOOLCHAIN_PATH="$(dirname "$(dirname "$(command -v arm-none-eabi-gcc)")")"
export GNUARMEMB_TOOLCHAIN_PATH

(cd "$ws" && west build -s zmk/app -d "$build" \
    -b framework_wireless_tp_kb/nrf54lm20a/cpuapp/zmk -- \
    -DSHIELD=m0110 \
    -DZMK_CONFIG="$repo/config" \
    "-DZMK_EXTRA_MODULES=$fw;$repo/config")

echo "Signed image: $build/zephyr/zmk.signed.bin"
