#!/usr/bin/env bash
#
# Wait for the Control Board's bootloader, then upload an image and restart.
# Hold the pairing button while plugging the board in to start the bootloader.
#
#   scripts/flash-framework.sh [image] [seconds to wait]
set -euo pipefail

repo="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
image="${1:-$repo/build-cb/zephyr/zmk.signed.bin}"
wait_s="${2:-600}"
mcumgr="$(command -v mcumgr || echo "$HOME/go/bin/mcumgr")"

[ -f "$image" ] || { echo "no image at $image" >&2; exit 1; }
[ -x "$mcumgr" ] || { echo "mcumgr not found" >&2; exit 1; }

echo "Waiting for the bootloader (green LED)..."
end=$((SECONDS + wait_s))
while [ $SECONDS -lt $end ]; do
    for port in /dev/cu.usbmodem*; do
        [ -e "$port" ] || continue
        conn=(--conntype serial --connstring "dev=$port,baud=115200")
        # Only the bootloader answers this, so other boards are left alone.
        if "$mcumgr" "${conn[@]}" -t 2 -r 1 image list >/dev/null 2>&1; then
            echo "Bootloader on $port"
            "$mcumgr" "${conn[@]}" image upload "$image" 2>&1 | tr '\r' '\n' | tail -1
            "$mcumgr" "${conn[@]}" reset
            exit 0
        fi
    done
    sleep 1
done
echo "no bootloader within $wait_s s" >&2
exit 1
