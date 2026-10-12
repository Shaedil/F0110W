#!/usr/bin/env bash
#
# Host-side tests for the M0110 wire decoder, the battery estimator, the low
# battery cutoff rule, the clipboard module and the profile report and names.
# No Zephyr workspace needed.
set -euo pipefail

here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(dirname "$here")"
out="$(mktemp -d)"
trap 'rm -rf "$out"' EXIT

: "${CC:=cc}"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -o "$out/m0110_decode_test" \
    "$here/m0110_decode_test.c" \
    "$root/config/drivers/kscan/m0110_decode.c"
"$out/m0110_decode_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -o "$out/battery_estimator_test" \
    "$here/battery_estimator_test.c" \
    "$root/config/drivers/sensor/battery_estimator.c"
"$out/battery_estimator_test"

"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -o "$out/low_battery_test" \
    "$here/low_battery_test.c" \
    "$root/config/src/low_battery.c"
"$out/low_battery_test"

pure=("$root/config/clipboard/clip_proto.c" "$root/config/clipboard/clip_text.c")

# The wire format and the text-to-keystroke map, which have no dependencies.
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -o "$out/clipboard_test" \
    "$here/clipboard_test.c" "${pure[@]}"
"$out/clipboard_test"

# clipboard.c itself, against tests/fake standing in for Zephyr and ZMK.
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$here/fake" \
    -o "$out/clipboard_sim_test" \
    "$here/clipboard_sim_test.c" "${pure[@]}"
"$out/clipboard_sim_test"

# The same with the limit on messages between helpers below the limit on text,
# so the buffer has room past it and only the limit check can refuse a message.
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -DCLIP_TEST_SMALL_OPAQUE -DCONFIG_ZMK_CLIPBOARD_OPAQUE_MAX_LEN=64 \
    -Wno-unused-function -Wno-unused-const-variable \
    -I "$here/fake" \
    -o "$out/clipboard_sim_small" \
    "$here/clipboard_sim_test.c" "${pure[@]}"
"$out/clipboard_sim_small"

# profile_report.c, against the same fakes, with the naming rules it uses.
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -I "$here/fake" \
    -o "$out/profile_report_test" \
    "$here/profile_report_test.c" "$root/config/src/profile_names.c"
"$out/profile_report_test"

# The same with the low battery cutoff built in.
"$CC" -std=c11 -Wall -Wextra -Werror -O1 \
    -DCONFIG_M0110_LOW_BATTERY_CUTOFF=1 \
    -I "$here/fake" \
    -o "$out/profile_report_cutoff_test" \
    "$here/profile_report_test.c" "$root/config/src/profile_names.c"
"$out/profile_report_cutoff_test"
