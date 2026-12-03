# Using NullSynth

The examples run from the root of the repository. To build and flash the firmware, see [building.md](building.md).

## Command interface

Commands are lines of ASCII text on the serial port, ending with LF. Every command gets one reply line: `OK [key=value ...]` or `ERR <reason>`. Notifications, such as a finished test, are separate lines that start with `EVT`.

`tools/nullsynth.py` sends one command and prints the reply. It finds the port by itself when only one board is connected; use `--port` otherwise.

```sh
python3 tools/nullsynth.py version
python3 tools/nullsynth.py audio loopback
python3 tools/nullsynth.py stats
python3 tools/nullsynth.py stop
python3 tools/nullsynth.py --listen 10    # print EVT lines for 10 seconds
```

`nullsynth.py` uses POSIX terminal APIs, so it runs on macOS and Linux. On Windows, use any serial terminal or library with the COM port of the device.

## Commands

| Command | Action |
|---|---|
| `help` | List the commands |
| `version` | Firmware version, serial number, VID and PID |
| `status` | Current modes, sample rate, bit depths, volume and mute settings, uptime and more |
| `stats` / `stats reset` | Read or clear the counters |
| `stop` | Return to the default behaviour, and clear drift and packet injection |
| `audio loopback` | Send the host's output back on the input, bit for bit |
| `audio latency` | Answer each impulse on the output with an impulse on the input |
| `audio tones [left_hz right_hz]` | A sine on each input channel (default 1000 and 1500 Hz) |
| `audio drift <ppm>` | Offset the device clock by −1000 to +1000 ppm (0 = nominal) |
| `audio inject <drop\|dup> [every]` | Drop or duplicate every n-th input packet (default 1000) |
| `audio inject off` | Stop the injection |
| `midi echo` | Send every received message back |
| `midi sweep [interval_us]` | Sweep CC, pitch bend and aftertouch on all channels (default one message per 1000 µs, 0 = as fast as possible) |
| `midi smf` | Play the embedded song with MIDI clock |
| `midi flood [count]` | Send `count` pitch bend messages (default 100000) as fast as the host reads |
| `usb disconnect [ms]` | Disconnect for `ms` milliseconds (10–60000, default 1000), then reconnect |
| `usb profile [n [revert_s]]` | Show the profile, or re-enumerate with profile `n`, optionally going back to profile 0 after `revert_s` seconds |
| `reboot` | Restart the firmware |
| `reboot bootsel` | Restart into the bootloader |

The serial port disappears during `usb disconnect` and `usb profile`. Wait until it is back (about 2 seconds after the reconnect) before you send the next command.

## Test results

Tests that end by themselves send a notification and go back to the default behaviour:

```
EVT midi <test> done packets=<n> ms=<t>
```

`packets` counts the USB-MIDI packets between the markers, and `ms` the time from the start to the end marker.

The generated MIDI tests (`sweep`, `smf` and `flood`) are framed by two SysEx messages, `F0 7D "NullSynth <test> start" F7` and `F0 7D "NullSynth <test> end" F7`. Ignore everything before the start marker: the device may still have default messages queued from before the host started to read.

When the host changes the sample rate or starts or stops a stream, the device sends:

```
EVT audio format rate=48000 out_bits=16 in_bits=24
```

## Profiles

A profile sets the number and names of the MIDI ports. Each profile has its own PID, because Windows caches descriptors per VID and PID. The device starts in profile 0 after every reset.

| Profile | PID | MIDI ports | Port names |
|---|---|---|---|
| 0 | `0x0001` | 1 | Host default |
| 1 | `0x0002` | 4 | `Test Port A` to `Test Port D` |
| 2 | `0x0003` | 8 | Host default |
| 3 | `0x0004` | 3 | `日本語ポート`, `Ünïcödé Pört`, `🎹 Keys ♪` |

## Status LED

| State | RGB LED | Single-colour LED |
|---|---|---|
| Not configured by a host | Red | Slow blink |
| Idle | Green | On |
| Audio streaming | Blue | Fast blink |
| Command received / restart pending | White (brief flash) | Off (brief) |
| USB suspended | Off | Off |

## macOS test tools

`tools/macos/` holds Swift command-line tools that run a test over the serial port, check the result through Core Audio or Core MIDI, and exit with 1 on failure, so they can be used in CI as they are. Build each with `swiftc`:

```sh
swiftc -O -o miditest tools/macos/miditest.swift
./miditest sweep
```

| Tool | Use |
|---|---|
| `miditest echo [sysex_bytes ...]` / `sweep [interval_us]` / `smf` / `flood [count]` / `abort` / `ports [count]` | Run and check a MIDI test |
| `audiotest [--bits 16\|24] loopback [s]` / `latency [n]` / `tones [l r]` / `drift <ppm> [s]` / `inject <drop\|dup> [every] [s]` / `rate` | Run and check an audio test |
| `midimon [seconds]` | Print the MIDI the device sends |
| `cafmt "NullSynth" [rate] [bits]` | Show or set the sample rate and bit depth |
| `caplay "NullSynth" <seconds> <freq>` | Play a sine to the device |

## Limitations

- USB is Full Speed, so audio is limited to stereo at 44.1 or 48 kHz.
- The volume and mute controls are reported but not applied, so the audio path stays bit-exact.
- NullSynth uses the [pid.codes] test VID/PIDs `1209:0001`–`1209:0004`. They are for in-house testing only and are not unique: do not distribute or sell devices with this firmware.

[pid.codes]: https://pid.codes/
