# M0110 ZMK converter, Framework Control Board

This is ZMK firmware that converts an Apple M0110 or M0110A keyboard to USB and
Bluetooth. It runs on the Control Board from Framework's wireless keyboard,
which has an nRF54LM20A chip. The nice!nano v2 build is on the `nice-nano`
branch.

![The bottom half of an M0110 case with the Control Board, boost module, level shifter, toggle switch and LiPo battery wired up inside](docs/control-board-build.jpg)

Typing over USB and Bluetooth, running on the battery alone, charging, and the
power switch have all been tested.

## Hardware

- Framework's wireless keyboard Control Board, which runs the firmware and
  charges the battery
- An Apple M0110 or M0110A
- A TPS61023 boost module (Adafruit's 4-pin MiniBoost), which makes the 5 V the
  M0110 needs from the battery
- A 4-channel BSS138 level shifter (2 channels are used), because the M0110's
  signals are 5 V and the Control Board's pins can only take 3.3 V
- A LiPo battery with a protection circuit, about 1000 mAh or more
- A 2-pin JST-PH connector, so that the battery can be unplugged
- A toggle switch, which is used as the power switch

## Wiring

| From | To |
| --- | --- |
| Control Board VBAT hole | battery +, through the JST-PH connector |
| Control Board GND hole | battery -, through the JST-PH connector |
| Control Board VBAT test pad | boost VIN |
| Control Board G2 test pad (ground) | boost GND |
| Control Board KO_0 P1.00 | boost EN |
| Boost 5V | shifter HV |
| Control Board 3.3V | shifter LV |
| Control Board GND hole | shifter GND, LV side |
| Control Board KI_1 P0.01 | shifter LV1 |
| Control Board KI_2 P0.02 | shifter LV2 |
| Shifter HV | M0110 pin 4, +5V |
| Shifter HV1 | M0110 pin 3, DATA |
| Shifter HV2 | M0110 pin 2, CLOCK |
| Shifter GND, HV side | M0110 pin 1, GND |
| Control Board Mode P3.05 | toggle switch, middle terminal |
| Control Board out2_3.3V | toggle switch, either outer terminal |

JST-PH plugs do not have a standard polarity, so check which side of the
battery's plug is + with a meter first. Plugging the battery in backwards can
destroy the board.

The boost module always runs from the battery, so the M0110 does not lose power
when USB is plugged in or unplugged. This also means that the battery has to
stay connected while USB is plugged in. The firmware charges the battery without
a thermistor, so nothing checks the battery's temperature.

## Power switch

The Control Board has its own slide switch (S1), but it cannot be reached once
the board is inside the case, so a toggle switch was added on the same Mode pin.

**S1 has to stay at OFF.** When S1 is ON, it holds the Mode pin high and the
toggle switch does nothing.

Turning the toggle switch on gives the M0110 its 5 V and turns on Bluetooth.
Turning it off cuts both, although the Control Board stays on at idle and still
charges the battery. The toggle switch only carries a signal, so any small
switch works. To build without it, set `CONFIG_M0110_POWER_SWITCH=n` in
`config/m0110.conf`.

## Building

The board files and the Zephyr 4.5 workspace come from
[zmk-config-fw-cb](https://github.com/Shaedil/zmk-config-fw-cb). Clone it next
to this repository, or set `FW_CB` to its path, and then run:

```bash
../zmk-config-fw-cb/scripts/build.sh --setup   # once, about 4 GB
./scripts/build-framework.sh                   # builds and signs
```

The tests run on the computer and do not need Zephyr:

```bash
./tests/run.sh
```

## Flashing

This needs `mcumgr`. Unplug both the battery and USB, and then run:

```bash
./scripts/flash-framework.sh
```

Hold the pairing button while plugging USB in, and let go when the LED turns
green. The upload takes several minutes.

## Clipboard

The keyboard can carry text between computers. Copy on one computer, switch the
Bluetooth profile, and paste on the other.

The computer being copied from has to run a helper, because a keyboard cannot
read a clipboard. On a Mac the helper is the M0110HUD app, and on Windows and
Linux it is `helper/m0110_clipboard.py`. Both are on the `m0110-hud` branch.

The computer being pasted into does not need the helper. If it has one, the text
goes onto its clipboard and pastes as usual. If it does not, the keyboard
catches Cmd-V or Ctrl-V and types the text out on a US layout. Accented letters
lose their accents, other scripts and emoji are dropped, and line breaks and
tabs are typed as spaces. Pressing any key stops the typing.

Images, and text over 16384 bytes, only work between 2 computers that both run
the helper. The helpers send them over the local network, encrypted with a key
that only travels through the keyboard. If the computers cannot reach each
other, the keyboard carries the content itself, which takes several seconds and
scales images down to fit.

The keyboard keeps the copied text in RAM only. It is wiped after 2 minutes, at
reset, or when something newer is copied on a computer the keyboard can see.
Only paired computers can read or write it, and the helpers skip anything a
password manager marks as concealed.

Limits:

- The helper uses Bluetooth, so a computer connected only by USB can be pasted
  into but not copied from.
- The keyboard cannot see a copy made with the mouse on a computer without the
  helper, so a paste there types the older text until the 2 minutes are up.
- On a computer without the helper, the keyboard cannot tell whether Cmd-V or
  Ctrl-V means paste, so it takes both. Ctrl-V in a terminal or Win-V will type
  the text too.

`CONFIG_ZMK_CLIPBOARD_MAX_LEN` sets the 16384 byte limit, and
`CONFIG_ZMK_CLIPBOARD=n` leaves the clipboard out. The details are in
`helper/PROTOCOL.md` on the `m0110-hud` branch.

## Profile report

ZMK stays connected to every paired computer, but only the computer on the
active profile gets the keys. The other computers still show the keyboard as
connected. To make up for this, the keyboard tells each connected computer
which profile is active and which one is its own, and the M0110HUD app uses that
to show "Moved to ..." and "Moved back".

The format is described in `config/src/profile_report.c`, and
`CONFIG_ZMK_PROFILE_REPORT=n` leaves it out.

## License

MIT
