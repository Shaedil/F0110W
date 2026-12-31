# M0110 ZMK converter, Framework Control Board

ZMK firmware that converts an Apple M0110/M0110A to USB and Bluetooth, running
on the Control Board from Framework's wireless keyboard (nRF54LM20A). For the
nice!nano v2 build, see the `nice-nano` branch.

![The bottom half of an M0110 case with the Control Board, boost, level shifter and LiPo cell wired up inside](docs/control-board-build.jpg)

Typing over USB, charging and the power switch have been tested on the board.
Bluetooth and running from the battery alone have not been tested yet.

## Hardware

| Part | What it does |
| --- | --- |
| Framework wireless keyboard Control Board | Runs the firmware, handles USB and Bluetooth, and charges the cell |
| Apple M0110 or M0110A | The keyboard, which needs 5 V |
| TPS61023 boost module, Adafruit's 4-pin MiniBoost | Makes 5 V for the M0110 from the cell |
| BSS138 level shifter, 4-channel | Sits between the M0110's 5 V signals and the Control Board's 3.3 V pins. Two channels are used |
| LiPo cell with a protection circuit, about 1000 mAh or more | Powers everything, and must always be connected |
| 2-pin JST-PH connector | Lets the cell unplug |
| Toggle switch | Added as the power switch, since the case covers the Control Board's own slide switch |

## Wiring

| From | To |
| --- | --- |
| Control Board VBAT hole | cell +, through the JST-PH connector |
| Control Board GND hole | cell -, through the JST-PH connector |
| Control Board VBAT test pad | boost VIN |
| Control Board G2 test pad (ground) | boost GND |
| Control Board KO_0 P1.00 | boost EN |
| Boost 5V | shifter HV |
| Control Board 3.3V | shifter LV |
| Control Board GND hole | shifter GND, LV side |
| Control Board KI_1 P0.01 | shifter LV1 |
| Control Board KI_2 P0.02 | shifter LV2 |
| Shifter HV1 | M0110 pin 3, DATA |
| Shifter HV2 | M0110 pin 2, CLOCK |
| Shifter HV | M0110 pin 4, +5V |
| Shifter GND, HV side | M0110 pin 1, GND |
| Control Board Mode P3.05 | toggle switch, middle terminal |
| Control Board out2_3.3V | toggle switch, either outer terminal |

Open `docs/wiring-cb.html` in a browser for the full drawing, with the checks to
make before powering it up. JST-PH plugs have no standard polarity, so check
the cell's + with a meter first. Reversed, it can destroy the board.

The boost always runs from the cell, so the M0110 keeps its power when USB is
plugged in or unplugged. The firmware charges the cell without a thermistor, so
nothing checks its temperature.

## Power switch

**Set the Control Board's own slide switch (S1) to OFF and leave it there.** At
ON it holds the Mode pin high, and the toggle switch does nothing.

The toggle switch uses the same Mode pin and only carries a signal, so any small
switch will do. The firmware reads it:

- **On:** the M0110 gets 5 V, and Bluetooth is on.
- **Off:** the boost and Bluetooth turn off. The Control Board stays on at idle
  and still charges the cell.

`CONFIG_M0110_POWER_SWITCH=n` leaves this out.

## Building

The board files and the Zephyr 4.5 workspace come from
[zmk-config-fw-cb](https://github.com/Shaedil/zmk-config-fw-cb). Clone it next
to this repository, or point `FW_CB` at it:

```bash
../zmk-config-fw-cb/scripts/build.sh --setup   # once, about 4 GB
./scripts/build-framework.sh                   # builds and signs
```

## Flashing

Unplug the cell and USB, then run:

```bash
./scripts/flash-framework.sh
```

Hold the pairing button while plugging USB in, and let go when the LED turns
green. The upload takes several minutes. It needs `mcumgr`.

## Clipboard

The keyboard carries text between computers: copy on one, switch Bluetooth
profile, and paste on the other. It holds the last text copied and hands it to
the next computer it is switched to. Images can be carried too, but only
between computers that both run a helper.

A keyboard cannot read a clipboard, so the computer that is copied from runs
a helper that sends each new clip over: the M0110HUD app on a Mac, and
`helper/m0110_clipboard.py` on Windows and Linux, both on the `m0110-hud`
branch. The computer that is pasted into does not need a helper:

- With a helper there, the clip goes onto its clipboard when the keyboard
  switches to it, and paste is an ordinary paste.
- Without one, the keyboard swallows the paste (V with Cmd or Ctrl) and types
  the clip out as plain text on a US layout, at a few dozen characters a
  second. Accented letters lose their accents, other scripts and emoji are
  dropped, and a line break or tab is typed as a space. Pressing any key
  stops it.

An image, or text too long for the keyboard, goes between two computers that
both run a helper. The keyboard carries a short message saying where the
content is, and the helper on the second computer fetches it from the first
over the local network, encrypted with a key that only ever travels through
the keyboard. If the two cannot reach each other, the content comes through
the keyboard instead, with an image scaled down to fit; that takes a good few
seconds. A computer without a helper cannot be handed an image at all, and a
paste there is left alone. `helper/PROTOCOL.md` on the `m0110-hud` branch has
the details.

The clip is kept only in RAM. It is wiped after two minutes, when anything
newer is copied on any computer the keyboard can see, and at reset. The
service needs an encrypted link, so only paired computers can read or write
it, and the helpers skip what password managers mark as concealed.

Limits: 16384 bytes of text, set by `CONFIG_ZMK_CLIPBOARD_MAX_LEN`; longer
text goes the way images do. A copy made with the mouse on a computer without
a helper is invisible to the keyboard, so for those two minutes a paste there
types the older clip. The keyboard cannot tell which of Cmd-V and Ctrl-V is
paste on a computer without a helper, so it takes both: with a clip in hand,
Ctrl-V in a terminal or Win-V types it too. The helper reaches the keyboard
over Bluetooth, so a computer connected by USB alone can be pasted into but
not copied from. `CONFIG_ZMK_CLIPBOARD=n` in `config/m0110.conf` builds
without any of it.

```bash
./tests/run.sh              # host tests, no Zephyr needed
```

## Profile report

ZMK stays connected to every paired computer and only sends keys to the active
profile, so a computer the keyboard has been switched away from still shows it
as connected and gets no keys. A small GATT service tells each connected
computer which profile is active and which one is its own, and notifies it on
every switch. The M0110HUD app uses it to say "Moved to ..." and
"Moved back". It needs an encrypted link, like the clipboard.
`config/src/profile_report.c` has the format, and
`CONFIG_ZMK_PROFILE_REPORT=n` leaves it out.

## License

MIT
