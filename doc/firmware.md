# MIDI Audio Tester Firmware

The firmware turns a XIAO RP2040 into a class-compliant USB composite device: UAC2 audio (stereo in and out), USB MIDI 1.0 and a CDC-ACM command port. It follows the spec draft "USB MIDI/オーディオ テストデバイス 簡易仕様書". This page records how the current version (0.1.0) implements it and which open items of the spec were decided.

## Status

| Area | State |
|---|---|
| Composite device (UAC2 + MIDI + CDC), class drivers only | Done, verified on macOS |
| 1200 bps touch to BOOTSEL, `reboot`, watchdog | Done, verified on macOS |
| Command interface: `help` `version` `status` `stats` `stop` `reboot` | Done |
| Default behaviour: random MIDI, sine sweep, discard input | Done, verified on macOS |
| MIDI test functions (echo, sweeps, SMF, throughput, re-enumeration) | Not started |
| Audio test functions (loopback, latency, channel tones, drop/dup, drift, disconnect) | Not started |
| Windows | Not tested yet |

## Decisions on the spec's open items

| Item | Decision |
|---|---|
| VID/PID | `1209:0001` (pid.codes test PID), development only |
| Names | Product `MIDI Audio Tester`, manufacturer `Test Lab`, CDC interface `MIDI Audio Tester Control` |
| Serial number | Flash unique ID, 16 hex digits (`pico_get_unique_board_id_string`) |
| Audio bit depth | Both: alt 1 = 16-bit in 2-byte subslots, alt 2 = 24-bit in 3-byte subslots, on both directions |
| Sample rates | 44.1 kHz and 48 kHz (one clock source shared by both directions), default 48 kHz |
| Default sweep | Logarithmic sine sweep 20 Hz to 20 kHz over 10 s, repeating, −6 dBFS, same signal on L and R |
| Default MIDI | Channel 1. Every 50–500 ms (random): 70 % a note on (note 36–96, velocity 1–127, length 50–500 ms), 30 % a CC (1, 7, 10, 11 or 74, random value) |
| Terminal types | Output: speaker (0x0301). Input: microphone (0x0201) |

## Source layout

| File | Role |
|---|---|
| `src/main.c` | Initialization, core0 main loop, watchdog, USB device callbacks |
| `src/usb_descriptors.c/.h` | Device, configuration (assembled at runtime), BOS and string descriptors; host OS guess |
| `src/tusb_config.h` | TinyUSB configuration |
| `src/audio.c/.h` | UAC2 control requests, device→host packet builder, host→device reader, feedback |
| `src/midi.c/.h` | Core0 MIDI task: forwards the generated pattern, reads input |
| `src/gen.c/.h` | Core1: sweep generator and MIDI pattern, with lock-free queues to core0 |
| `src/cmd.c/.h` | CDC command parser, replies, notifications, 1200 bps touch, reboot |
| `src/led.c/.h`, `src/ws2812.pio` | Status LED |
| `src/stats.h` | Counters for the `stats` command |

Core0 runs `tud_task()` and everything that touches the USB stack. Core1 only generates data: audio frames into a 1024-frame ring (interleaved stereo, Q31) and USB-MIDI event packets into a 256-entry queue. Core1 also bumps a heartbeat counter. Core0 feeds the watchdog (2 s timeout) only while that counter keeps moving, so a hang on either core resets the board.

## USB configuration

| Interface | Function | Endpoints |
|---|---|---|
| 0 | Audio Control (UAC2, IAD over 0–2) | — |
| 1 | Audio Streaming, host → device | `0x01` ISO OUT (async), `0x82` ISO IN feedback |
| 2 | Audio Streaming, device → host | `0x81` ISO IN (async) |
| 3 | Audio Control (UAC1, MIDI, IAD over 3–4) | — |
| 4 | MIDI Streaming, 1 port | `0x03` bulk OUT, `0x83` bulk IN |
| 5 | CDC Communication (IAD over 5–6) | `0x84` interrupt IN |
| 6 | CDC Data | `0x05` bulk OUT, `0x85` bulk IN |

The UAC2 topology is: clock source (ID 4, internal programmable, 44.1/48 kHz) → USB streaming input terminal (1) → feature unit (2) → speaker output terminal (3), and microphone input terminal (0x11) → feature unit (0x12) → USB streaming output terminal (0x13). Both feature units have master mute and volume (−60 to 0 dB in 1 dB steps). The device stores the values and reports them in `status`, but does not apply them, so the data path stays bit-exact whatever the host sets.

### Audio clocking

- **Device → host.** Each packet is built when the previous one has been sent. A fractional accumulator decides how many frames go into it (48 at 48 kHz; 44 or 45 at 44.1 kHz). The frames come from the core1 ring. A short ring pads the packet with silence and counts `in_underruns`. A configuration change flushes the ring; the output stays silent until 128 new frames are ready, and that does not count as an underrun.
- **Host → device.** Packets are read and counted, then discarded. The feedback endpoint reports the nominal rate as a fixed value (48.0 or 44.1 samples per frame); the host follows it exactly. The value is set by the application (`tud_audio_fb_set`), not by TinyUSB's FIFO-level method, so that drift can later be simulated by offsetting it.
- **Feedback format.** On Full Speed, macOS accepts only 10.14 in 3 bytes and Windows only 16.16 in 4 bytes. The firmware guesses the host OS from the order of its descriptor requests (Windows: device, config, BOS; macOS: device, string, …; Linux: device, BOS, config). It then patches the feedback endpoint's `wMaxPacketSize` and turns on TinyUSB's format correction for macOS. The guess is frozen while the device is configured.

## Command interface

Line-based ASCII on the CDC port. Commands end with LF (CR is ignored). Every command gets one reply line: `OK [key=value ...]` or `ERR <reason>`. Asynchronous notifications are single lines starting with `EVT ` and are only sent while the port is open (DTR set). Lines longer than 127 characters are rejected with `ERR line too long`.

| Command | Reply |
|---|---|
| `help` | `OK` followed by the command names |
| `version` | `OK version=0.1.0 serial=<id> vid=1209 pid=0001` |
| `status` | `OK audio=default midi=default rate=48000 out_alt=1 out_bits=16 in_alt=0 in_bits=0 out_mute=0 out_vol=0 in_mute=0 in_vol=0 fb=0x00300000 host=macos reset=power uptime_ms=...` (`*_vol` in 1/256 dB, `fb` in 16.16, `reset` is `power`, `soft` or `watchdog`) |
| `stats` | `OK` followed by every counter in `src/stats.h` and `midi_gen_drops` |
| `stats reset` | Clears the counters |
| `stop` | Returns audio and MIDI to the default behaviour |
| `reboot` | Replies, then restarts the firmware |
| `reboot bootsel` | Replies, then restarts into the UF2 bootloader (same as the 1200 bps touch) |

### 1200 bps touch

When DTR drops while the line coding is 1200 bps, the firmware restarts into BOOTSEL after 20 ms. That is what `stty -f $PORT 1200` and `tools/mat.py --bootsel` do: open the port, set 1200 baud, close it.

## Status LED

| Colour | Meaning |
|---|---|
| Red | Not configured by a host |
| Green | Configured, idle |
| Blue | Audio streaming in either direction |
| White | Command received (brief flash) or reboot pending |
| Off | Bus suspended |
