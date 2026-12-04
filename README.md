# NullSynth

<img src="doc/images/xiao-rp2040.jpg" width="500" alt="NullSynth running on a Seeed Studio XIAO RP2040">

NullSynth is firmware that turns an RP2040 board, such as the [Seeed Studio XIAO RP2040] or the Raspberry Pi Pico, into a USB MIDI and USB audio test device. Its tests are started with text commands over a serial port, or over MIDI SysEx.

[Seeed Studio XIAO RP2040]: https://wiki.seeedstudio.com/XIAO-RP2040/

The device is class compliant: it works with the operating system's standard drivers. It shows up as a composite of three functions:

| Function | Use |
|---|---|
| USB Audio Class 2.0 | Stereo in and out, 44.1 or 48 kHz, 16 or 24 bits, asynchronous with feedback |
| USB MIDI 1.0 | One input and one output port (more in other [profiles](doc/usage.md#profiles)) |
| CDC-ACM (serial port) | Text commands that start and stop tests, and statistics (the main control route) |

While no test is running, the device does something by default: it sends random notes and CCs on MIDI channel 1, sends a logarithmic sine sweep (20 Hz to 20 kHz over 10 s, −6 dBFS) on the audio input, and discards whatever the host plays or sends.

## Features

**MIDI tests**

- Echo of every message back to the host, except SysEx
- Sweeps of CC, pitch bend and aftertouch on all 16 channels
- Playback of an embedded Standard MIDI File, with MIDI clock and a tempo change
- Sending at maximum throughput, in an order the host can check
- Re-enumeration with other port counts and port names, including non-ASCII names

**Audio tests**

- Bit-exact digital loopback (host output → device → host input)
- Round-trip latency with impulses (the device adds exactly 2 ms)
- A different tone on each channel, to check the channel mapping
- A notification whenever the host changes the sample rate or bit depth
- Deliberately dropped or duplicated packets
- Simulated clock drift of up to ±1000 ppm

**Common**

- The same commands over MIDI SysEx, for hosts without serial ports such as iPhone, and for Android
- Self-timed disconnect and reconnect, also while streaming
- Counters for received frames, underruns and more
- Firmware update without touching the board (1200 bps touch into the bootloader)
- A watchdog that restarts the device if it hangs
- A unique serial number per board, so several devices on one host can be told apart

## Requirements

- An RP2040 board and a USB cable. No other parts are needed. The firmware has been tested on the Seeed Studio XIAO RP2040, which is the default target. RP2350 boards (Raspberry Pi Pico 2 and others) are not supported.
- To build: [Pico SDK] 2.2.0 or later, the Arm GNU Toolchain, CMake and Ninja
- To flash: [picotool], or a file copy onto the bootloader drive
- Python 3 for the command-line helper (standard library only)

[Pico SDK]: https://github.com/raspberrypi/pico-sdk
[picotool]: https://github.com/raspberrypi/picotool

The device has been tested on macOS. Windows support is planned but has not been tested yet.

## Documentation

- [Building and flashing](doc/building.md): building for the XIAO RP2040 or another RP2040 board, and putting the firmware on it
- [Usage](doc/usage.md): the command interface, test results, profiles, the status LED, the macOS test tools and limitations
- [Specification](doc/spec.md): the requirements
- [Firmware](doc/firmware.md): how the firmware works, in detail: USB layout, clocking, the exact content of each test
