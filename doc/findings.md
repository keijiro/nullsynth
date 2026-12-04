# Findings

## XIAO RP2040 hardware

| Function | GPIO | Notes |
|---|---|---|
| RGB LED (WS2812) data | 12 | `PICO_DEFAULT_WS2812_PIN` |
| RGB LED power | 11 | `PICO_DEFAULT_WS2812_POWER_PIN`. **Must be driven high**, or the LED stays dark |
| User LED | 25 | `PICO_DEFAULT_LED_PIN`. Active low (`PICO_DEFAULT_LED_PIN_INVERTED 1`) |

- The SDK ships a board definition: `PICO_BOARD=seeed_xiao_rp2040` (`src/boards/include/boards/seeed_xiao_rp2040.h`).
- The board has two buttons: **B** (BOOT) and **R** (RESET). Holding B while pressing R, or while plugging in the cable, enters BOOTSEL.
- The WS2812 is very bright. A maximum level of 64/255 with gamma 2.2 looks comfortable.

## Driving the WS2812

- The WS2812 takes 24 bits per pixel in GRB order, MSB first, at 800 kHz. PIO generates the timing, so the CPU only pushes words into the TX FIFO.
- PIO setup: shift left, autopull at 24 bits, joined TX FIFO, clock divider set to `clk_sys / (800 kHz × 10 cycles per bit)`.
- Shift the 24-bit value left by 8 before `pio_sm_put_blocking`, because the data has to be left-aligned in the 32-bit word.

## USB identities of the board

| State | Product string | VID:PID | Notes |
|---|---|---|---|
| Factory firmware | `XIAO RP2040` (Seeed) | `2E8A:000A` | Pico SDK USB stdio, without the picotool reset interface |
| BOOTSEL (ROM) | `RP2 Boot` (Raspberry Pi) | `2E8A:0003` | Mass storage `RPI-RP2` plus the PICOBOOT interface |
| Our firmware (SDK `pico_stdio_usb`) | `Pico` | `2E8A:000A` | USB stdio and the picotool reset interface |

PID `0x000A` is the Pico SDK's default PID for USB stdio. MicroPython normally uses `0x0005`.

The serial port name (`/dev/cu.usbmodemNNN`) follows the USB location, not the device. It was `usbmodem101` on the first connection and `usbmodem2101` after the board was plugged into a different port.

## Ways to enter BOOTSEL without touching the buttons

1. **`picotool load -f` / `picotool reboot -f -u`**
   This needs firmware that exposes the picotool **reset interface**, a vendor interface added by the SDK's `pico_stdio_usb` (`PICO_STDIO_USB_ENABLE_RESET_VIA_VENDOR_INTERFACE`). The factory firmware lacks it. Our firmware has it.
2. **1200 bps touch**: `stty -f /dev/cu.usbmodem* 1200`
   SDK USB stdio reboots into BOOTSEL when the CDC port is opened at 1200 baud (`PICO_STDIO_USB_ENABLE_RESET_VIA_BAUD_RATE`, on by default). **This worked on the factory firmware** even though method 1 did not.

Both mechanisms belong to the SDK's USB stdio. A custom TinyUSB device that replaces stdio drops them, unless the firmware adds them back itself. For example, it can keep a CDC interface with stdio, add the reset interface through `pico_usb_reset_interface`, or call `reset_usb_boot()` on a command of its own. Without either, flashing needs the buttons.

## macOS USB accessory approval

**This was the only real obstacle during setup.**

- On Apple Silicon Macs, a USB device that has not been seen before is blocked until the user approves it. Approval is controlled under *System Settings → Privacy & Security → Allow accessories to connect*.
- A blocked device still appears in the IORegistry, but no driver is attached:
  ```sh
  ioreg -p IOService -l -w0 -r -n "RP2 Boot" | grep -E '^\s*[|+ -]*o '
  # blocked:  +-o RP2 Boot@...  <class IOUSBHostDevice, ..., !registered, !matched, ...>
  # approved: +-o RP2 Boot@...  <class IOUSBHostDevice, ..., registered, matched, ...>
  #             +-o IOUSBHostInterface@0 ...
  ```
- While blocked, the `RPI-RP2` volume does not mount and `picotool` reports `No accessible RP-series devices in BOOTSEL mode were found`. **This looks exactly as if the board never entered BOOTSEL.**
- The BOOTSEL ROM has a different USB identity from the application firmware. **Each new VID/PID or product combination may ask for approval again.** Expect this whenever a custom TinyUSB device descriptor changes.

**Lesson:** when a device seems to be missing, check `ioreg` before deciding that a reboot or mode switch failed. If the device is present but `!registered, !matched`, ask the user to approve the accessory, or to re-plug so the prompt appears again.

## Toolchain notes

- The Homebrew cask `gcc-arm-embedded` installs through a `.pkg` and needs `sudo`. To install without `sudo`, extract the cached package with `pkgutil --expand-full` and use the `Payload` directory as the toolchain root.
- Homebrew's `arm-none-eabi-gcc` *formula* does not include newlib, so it is not suitable for the Pico SDK. Use the Arm GNU Toolchain.
- The SDK finds a toolchain outside `PATH` through `PICO_TOOLCHAIN_PATH`.
- The SDK found the Homebrew `picotool` automatically (`Using picotool from /opt/homebrew/bin/picotool`), so it did not need to build its own copy.
- `python3` on this machine has no `pyserial`. Install it if you need serial scripting. Otherwise `stty` and `cat` are enough for quick checks:
  ```sh
  stty -f $PORT 115200 raw -echo && timeout 3 cat $PORT   # PORT=$(echo /dev/cu.usbmodem*)
  ```

## TinyUSB UAC2 and MIDI on the RP2040 (NullSynth firmware)

### ISO endpoints panic when a stream restarts

TinyUSB keeps ISO endpoints allocated across alternate settings (`TUP_DCD_EDPT_ISO_ALLOC`) and does not close them in the RP2040 driver when the host selects alt 0. A buffer that was armed before the stream stopped keeps its AVAILABLE bit. When the host selects a streaming alt again, the next transfer on that endpoint hits `panic("ep %02X was already available")` in `rp2040_usb.c`, and the firmware hangs until the watchdog resets it.

Symptoms: the first stream works; the second one (for example after a sample rate or format change on macOS) makes the device vanish, ffmpeg hangs, and `status` afterwards shows `reset=watchdog`.

Fix in the firmware (SDK untouched): `tud_audio_set_itf_close_EP_cb()` revokes the stale buffers of the closing interface. It sets EP_ABORT, waits for EP_ABORT_DONE, clears the buffer control register and releases the abort, for the data endpoint and, on the OUT interface, the feedback endpoint. Verified with repeated start/stop cycles across 44.1/48 kHz and 16/24-bit.

### Feedback endpoint format on Full Speed

- macOS accepts only 10.14 in 3 bytes (`wMaxPacketSize` 3). Windows accepts only 16.16 in 4 bytes. Linux accepts both. A single descriptor cannot satisfy both CI hosts.
- The host is told apart by the order of its descriptor requests after the device descriptor (TinyUSB `uac2_speaker_fb` example): Windows asks for config then BOS, Linux BOS then config, macOS a string first. The guess must be frozen once configured, or a late descriptor read could change the format mid-session.
- With a fixed feedback of 44.1 (10.14, 3 bytes), macOS sent exactly 44.0998 frames per packet on average (133,093 frames in 3,018 packets).

### macOS host behaviour

- macOS picked alt 1 (16-bit) by default. The 24-bit alt is selected from Audio MIDI Setup, or by setting the stream's physical format.
- AppleUSBAudio runs both streaming directions together: opening only the input also starts the output stream (with silence), and the other way round.
- A newly attached device did not become the default output.
- CoreMIDI sends about 12 USB-MIDI packets to the device each time a MIDI client starts, most likely MIDI-CI discovery SysEx. Tests that echo or count MIDI input must expect them.
- The MIDI IN endpoint was not read until a CoreMIDI client existed. Until then the TinyUSB TX FIFO (512 bytes = 128 packets) stays full and the generator drops events.
- The CDC port name gets the data interface number as its last digit: `/dev/cu.usbmodem2106` for interface 6.

### MIDI tests on macOS

Measured with `tools/macos/miditest` on this Mac:

| Test | Result |
|---|---|
| `flood 100000` | 78,000–112,000 messages/s depending on the run, which is 5 to 7 full 64-byte bulk packets per 1 ms frame |
| `sweep 0` | 12,240 messages in 170–530 ms |
| `echo` with a 1 MiB SysEx | Back in 4.4 s, about 240 KB/s each way, every byte intact |
| `smf` | Clock intervals average exactly 20.833 ms at 120 BPM and 16.667 ms at 150 BPM. Single intervals deviate by up to 0.3 ms in the host timestamps. Start to Stop is 14,400 ms ± 1 ms |

- A full-speed MIDI flood did not disturb audio: no underruns and no missed IN packets while recording.
- When the first CoreMIDI client connects, it first receives what is left in TinyUSB's TX FIFO from the default pattern (up to 128 packets, often tens of note and CC messages). This is why the generated tests are framed by markers.
- With no CoreMIDI client, macOS does not read the MIDI IN endpoint, so a test stalls after about 115 packets. `stop` still works; the queued remainder and the end marker arrive when a client connects.
- The MIDI-CI messages macOS sends when a client starts reached the device before `midi echo` was active, so they were discarded rather than echoed. A host that starts echo before it creates its MIDI client should get them back (not tested).

### Audio tests on macOS

Measured with `tools/macos/audiotest` on this Mac:

| Test | Result |
|---|---|
| `loopback` | Bit-exact at 44.1 and 48 kHz, 16-bit and 24-bit, also with 500 ppm of drift. The first sample comes back 192 sample times (4.0 ms) after it was played at 48 kHz: the 3 ms ring target plus about 1 ms |
| `latency` | 2.000 ms in sample times for every impulse at 48 kHz (1.995–2.018 ms at 44.1 kHz), which is the device's fixed turnaround. The HAL timestamps hide its own latency; it reports 50 (out) and 74 (in) frames of latency plus safety offset at 48 kHz with a 512-frame buffer |
| `drift` | +50 ppm measured as +50.1 ppm and −30 ppm as −28.9 ppm against host time (10 s, relative to a 0 ppm run that measured −4.4 ppm) |
| `inject dup` | Every duplicate shows up as a 48-frame repeat. Duplicates every 60 packets for 5 s (3,900 extra frames) did not overflow the loopback ring |

- `kAudioDevicePropertyActualSampleRate` stays at the nominal rate whatever the drift; the offset shows only in the IOProc's sample time against host time.
- Core Audio does not insert silence for a dropped (zero-length) input packet: the samples after it simply follow. **After about ten drops (about 480 frames at 48 kHz), the input goes wrong**: from then on the HAL delivers 12 to 76 frames of stale data in every 512-frame IO cycle, until the stream restarts. Sometimes it goes wrong earlier, with a block of input from one injection period before. The device sends exactly the requested zero-length packets (`in_dropped`), so this is the host's handling of missing samples. `audiotest inject drop` reports these as host artifacts.
- Changing the nominal sample rate while nothing streams sends the clock's SET_CUR right away, so `EVT audio format` arrives within a second.

### Re-enumeration on macOS

- Switching to the other test PIDs (`0x0002`–`0x0004`) brought no accessory approval prompt on this Mac; the new identities were registered and matched at once. A Mac set to ask for new accessories may behave differently, which is what `usb profile <n> <revert_s>` guards against.
- CoreMIDI names each port "<device> <iJack string>" (`NullSynth Test Port A`), or "<device> Port <n>" when the jack has no string. With a single unnamed port it is just the device name. Japanese, accented Latin and an emoji (a UTF-16 surrogate pair) all came through.
- CoreMIDI keeps the device name from the first time it saw a device and does not take a changed product string. After the rename to NullSynth, Core Audio and the USB registry showed `NullSynth`, but the MIDI source stayed `MIDI Audio Tester`. The saved names are in `~/Library/Preferences/ByHost/com.apple.MIDI.<UUID>.plist`. To pick up a new name, disconnect the device, delete its entries in Audio MIDI Setup's MIDI Studio window, and connect it again. A CI host that saw an older firmware needs the same cleanup.
- The CDC port reappears about 1.5–2 s after the device connects again; the MIDI ports and the audio device are back by then too.
- An ffmpeg avfoundation recording that is running when the device disconnects stops receiving data and hangs for good; it even ignores SIGTERM. The device itself comes back configured and streams normally afterwards.

### Default clip on macOS

Recorded with ffmpeg (avfoundation) from the device and compared with the converter's decoded clip (`make_clip.py --reference`) and with the resampler built for the computer:

| Stream | Result |
|---|---|
| 48 kHz, 16-bit, 25 s (two loop points) | Every frame matches the decoded clip |
| 48 kHz, 24-bit, 12 s | Every frame matches; the low 8 bits are always zero |
| 44.1 kHz, 16-bit, 25 s (two loop points) | Every frame matches the same resampler compiled for the computer: the coefficients computed with the RP2040's float library came out the same |

- No input underruns at either rate while recording, with the default MIDI pattern running on core1 at the same time. `audiotest tones`, `rate`, `latency` and `loopback` pass as before.
- Against afconvert's best resampler (`--src-complexity bats`), the device's 48 → 44.1 kHz output of the clip has an SNR of 52.8 dB. The difference lies almost all above 17 kHz, in the filter's transition band.
- The first recorded frame is 1836 to 2008 frames into the stream, as in PicoTape: ffmpeg drops about 42 ms at the start. The stream itself starts at the clip's first frame.
