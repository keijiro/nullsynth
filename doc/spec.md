# NullSynth Specification

A test device that makes one XIAO RP2040 a class-compliant USB MIDI and USB audio composite device. It stays connected to a CI machine, and CDC commands start its test behaviours without anyone touching it. While no command is active, it repeats a default behaviour (random MIDI and an audio clip in a loop).

This page is the requirements. How the firmware meets them, and the decisions taken on the open items, are in [firmware.md](firmware.md).

## Hardware

A Seeed Studio XIAO RP2040 on its own, with no external circuit. All input and output is digital data over USB, so no ADC/DAC or DIN MIDI jacks are needed.

| Item | Value |
|---|---|
| MCU | RP2040 (dual Cortex-M0+, 133 MHz, no FPU) |
| SRAM / flash | 264 KB / 2 MB |
| USB | USB-C, Full Speed (12 Mbit/s) device |
| Display | The onboard RGB LED shows the state (optional) |

## Software

Pico SDK and TinyUSB (`PICO_BOARD=seeed_xiao_rp2040`). The SDK's stdio_usb is not used; the firmware defines its own composite device descriptors.

- Core0: USB stack, CDC commands, MIDI send and receive
- Core1: generation of audio signals and MIDI patterns

## USB configuration

The device enumerates as a composite of CDC-ACM, USB MIDI and UAC2. All three work with the operating system's standard drivers.

| Function | Use | Initial configuration |
|---|---|---|
| CDC-ACM | Commands, 1200 bps touch | Virtual serial port |
| USB MIDI 1.0 | MIDI in and out | One port each way |
| UAC2 | Audio in and out | Stereo in and out, 48 kHz (switchable to 44.1 kHz). Host → device is asynchronous, with feedback |

The serial number is the RP2040's flash unique ID, so that several devices on one host can be told apart.

## Reset and firmware update

A 1200 bps touch on the CDC port restarts the device into BOOTSEL (the UF2 bootloader), so the firmware can be replaced without anyone touching the board.

- Trigger: DTR drops while the baud rate is set to 1200 (the Arduino convention)
- Update: once in BOOTSEL, the host writes the firmware with picotool or by copying a UF2 file
- A `reboot` command restarts the device normally
- A watchdog recovers the device from hangs

## Modes

After power-up the device repeats the default behaviour. A command switches it to a test behaviour. When the test ends, or on a `stop` command, it returns to the default behaviour.

The default behaviour:

- MIDI: sends random notes (on and off pairs) and CCs at random intervals. Received data is discarded.
- Audio: sends a preset audio clip, in an endless loop, on the recording side (device → host) continuously. The clip is stored compressed with [QOA](https://qoaformat.org) and plays at either sample rate; at the rate it was not made for, the device resamples it. Data on the playback side (host → device) is received and discarded.

## Command interface

Line-based text commands over CDC, one reply line per command.

- Format: ASCII, lines end with LF. A reply is `OK` or `ERR <reason>`
- Asynchronous notifications, such as a test finishing, are sent as single lines on the same port
- Basic commands: `version`, `status`, `stop`, `stats`, `reboot`

The same commands are also accepted as MIDI SysEx, for hosts that cannot open the CDC port (iOS, and some Android apps). CDC stays the main route; MIDI is a supplement.

- A command is one SysEx message with a fixed header and the command text; the reply comes back as a SysEx on the same port
- The device answers no other SysEx, so that a host that sends the device's output back to it (MIDI thru) does not start an endless exchange
- Commands are accepted in every mode, including while a test is running, without breaking the test's output

```
> audio loopback
OK
> stats
OK frames_in=... underrun=0
```

## Test functions

### MIDI

- Echo of every message back to the host, except SysEx
- Sweeps of CC, pitch bend and aftertouch on every channel
- Playback of an embedded SMF, with MIDI clock
- Continuous sending at maximum throughput
- Re-enumeration with a different number of ports or different port names, including non-ASCII names such as Japanese

### Audio

- Bit-exact check through a digital loopback
- Round-trip latency measurement with an impulse
- A different tone frequency on each channel, to check the channel mapping
- Sample rate switching
- Deliberate injection of dropped and duplicated packets
- Disconnection while streaming
- Simulated clock drift (the feedback value deliberately offset by tens of ppm)

### Common

- Self-timed soft disconnect and reconnect: the device removes the D+ pull-up and reconnects itself after a given time
- Statistics counters, such as received frames and underruns, readable over CDC

## Constraints

- USB is Full Speed, so stereo 48 kHz/24-bit in and out at the same time is about the limit. Multichannel audio and rates of 96 kHz and above are not supported.
- There is no FPU, so per-sample signal generation uses fixed point and table lookups.
- Flash is 2 MB, so embedded audio material has to be compressed: QOA (3.2 bits per sample) fits about 50 s of 48 kHz stereo. Test signals are generated on the fly where possible.
- Windows caches descriptors per VID/PID, so a re-enumeration that changes the configuration must also change the PID.
- The CDC port disappears during a soft disconnect, so the device reconnects on its own timer.
- The legacy WinMM API lets only one application open a MIDI port, so control goes over CDC, not MIDI. Control over MIDI is a supplement for cases where the controlling application can have the port to itself, or where CDC is not available.

## Open items

These were left to the implementation. The decisions are in [firmware.md](firmware.md).

- VID/PID and device names (pid.codes test PID during development)
- Command syntax and reply format
- Audio bit depth (16-bit only, or 24-bit as well)
- Default behaviour parameters (MIDI rate and channel)
- The embedded SMF
