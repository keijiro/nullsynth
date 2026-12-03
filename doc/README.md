# Documentation

Notes for developing USB devices with the Pico SDK and TinyUSB on a Seeed XIAO RP2040, using macOS on Apple Silicon. The project builds NullSynth, a USB MIDI/audio test device for CI machines.

| Document | Contents |
|---|---|
| [building.md](building.md) | Building and flashing NullSynth (for users) |
| [usage.md](usage.md) | Using NullSynth: commands, test results, profiles, LED, macOS test tools (for users) |
| [spec.md](spec.md) | Requirements for NullSynth |
| [firmware.md](firmware.md) | The NullSynth firmware: status, decisions, USB layout, command interface |
| [setup-history.md](setup-history.md) | The steps taken to set up the toolchain and flash the first test program, in order |
| [findings.md](findings.md) | What we learned about the hardware, the toolchain, flashing and macOS |
| [workflow.md](workflow.md) | Quick reference for building and flashing |

## Environment

| Item | Value |
|---|---|
| Host | macOS 27.2 (Apple Silicon, arm64) |
| Board | Seeed Studio XIAO RP2040 |
| Pico SDK | 2.2.0 (bundled TinyUSB) |
| Toolchain | Arm GNU Toolchain 15.3.Rel2 (arm-none-eabi-gcc 15.3.1) |
| picotool | 2.3.1 (Homebrew) |
| Build tools | CMake 4.5.1, Ninja (Homebrew) |
