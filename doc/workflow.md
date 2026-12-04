# Build & Flash Workflow

## Environment variables

```sh
export PICO_SDK_PATH=~/.pico-sdk/sdk/2.2.0
export PICO_TOOLCHAIN_PATH=~/.pico-sdk/toolchain/15_3_Rel2
```

## Serial port

The port name depends on which USB port or hub the board is plugged into, and on the firmware. It has been `/dev/cu.usbmodem101` and `/dev/cu.usbmodem2101` with SDK USB stdio, and `/dev/cu.usbmodem2106` with the NullSynth firmware (its CDC data interface is number 6). Look it up each time instead of hard-coding it:

```sh
PORT=$(echo /dev/cu.usbmodem*)   # assumes only one usbmodem device is connected
```

`tools/nullsynth.py` finds the port the same way and stops with an error if there are several.

## Build

```sh
cmake -S . -B build -G Ninja   # first time only
cmake --build build
```

The output is `build/nullsynth.uf2`.

## Flash

When the NullSynth firmware is running, use the 1200 bps touch to enter BOOTSEL, then load:

```sh
python3 tools/nullsynth.py --bootsel    # or: stty -f $PORT 1200
sleep 2
picotool load -x build/nullsynth.uf2
```

`picotool load -f` does not work with this firmware: it has no picotool reset interface ([spec.md](spec.md) keeps the device class compliant). `python3 tools/nullsynth.py reboot bootsel` does the same as the touch.

Other ways to flash:

```sh
# Drag-and-drop, once RPI-RP2 is mounted
cp build/nullsynth.uf2 /Volumes/RPI-RP2/
```

If nothing works, hold **B** and press **R** on the board to enter BOOTSEL manually.

## Talking to the device

```sh
python3 tools/nullsynth.py status          # one command, prints the reply
python3 tools/nullsynth.py stats reset
python3 tools/nullsynth.py --listen 10     # print EVT lines for 10 s
python3 tools/nullsynth.py --sysex status  # the command as MIDI SysEx (hex), nothing sent
```

`nullsynth.py` uses only the Python standard library (no pyserial).

## macOS helpers

Small Swift tools in `tools/macos/`, built with `swiftc -O -o <name> tools/macos/<name>.swift`:

| Tool | Use |
|---|---|
| `cafmt "NullSynth" [rate] [bits]` | Show or set the Core Audio sample rate and physical bit depth (the shown value may lag a set by a moment) |
| `caplay "NullSynth" <seconds> <freq>` | Play a sine to the device's output |
| `midimon [seconds]` | Print the MIDI the device sends |
| `miditest echo` / `sweep [interval_us]` / `smf` / `flood [count]` / `abort` / `ports [count]` | Run a MIDI test over CDC and check what arrives between the markers. Exits with 1 on failure |
| `miditest cmd` | Check commands over MIDI SysEx: replies and errors, no answer to other SysEx, a reply during `flood`, `stop` during echo, `usb disconnect`. Reboots the device over CDC at the end. Exits with 1 on failure |
| `audiotest [--bits 16\|24] loopback [s]` / `latency [n]` / `tones [l r]` / `drift <ppm> [s]` / `inject <drop\|dup> [every] [s]` / `rate` | Run an audio test over CDC with a Core Audio IOProc that plays and records at once, and check the result. Exits with 1 on failure |

After `usb profile <n>` or `usb disconnect`, wait until the CDC port is back (about 1.5–2 s after the reconnect on macOS) before sending the next command.

## Test song

`data/test_song.mid` is generated. After changing `tools/make_smf.py`, run it again (`python3 tools/make_smf.py`); the next build embeds the new file.

To record from the device: `ffmpeg -f avfoundation -i ":NullSynth" -t 3 -f s32le -c:a pcm_s32le out.raw`. Do not run `ffprobe` on an avfoundation device: it does not terminate.

## Troubleshooting

| Symptom | Check |
|---|---|
| `No accessible RP-series devices in BOOTSEL mode were found`, and no `RPI-RP2` volume | `ioreg -p IOUSB -l -w0 \| grep "USB Product Name"`. If `RP2 Boot` is listed, the device is blocked by macOS accessory approval. Approve it, or re-plug the cable |
| `Unable to locate reset interface on the device` | Expected with the NullSynth firmware. Use the 1200 bps touch |
| `status` shows `reset=watchdog` | The firmware hung or panicked and the watchdog restarted it. See the ISO endpoint note in [findings.md](findings.md) |
| The LED stays dark | On the XIAO RP2040, check that GPIO11 (WS2812 power) is driven high. On other boards, check which LED type the build picked (`NULLSYNTH_LED`, see [firmware.md](firmware.md#board-support)) |
