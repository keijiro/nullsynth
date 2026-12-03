# Setup History

These steps were carried out on 2026-12-02. They cover setting up the environment and flashing the first test program, an RGB LED fade.

## 1. Checking the connection

The board was connected over USB-C.

- `system_profiler SPUSBDataType` showed nothing on this macOS version, so we used the IORegistry instead:
  ```sh
  ioreg -p IOUSB -l -w0 | grep -E '"(USB Product Name|USB Vendor Name|idVendor|idProduct|USB Serial Number)"'
  ```
- Result:
  - Vendor / product: `Seeed` / `XIAO RP2040`
  - VID:PID: `0x2E8A:0x000A`
  - Serial number: `4150345536323202`
- Serial port: `/dev/cu.usbmodem101` (also `/dev/tty.usbmodem101`).
- No `RPI-RP2` volume was mounted, so the board was running its normal firmware and was not in BOOTSEL mode.
- We listened on the port at 115200 bps for 3 seconds and received nothing. The factory firmware does not print anything on its own.

## 2. Installing the toolchain

What was already installed: `cmake`, `ninja`, `make`, `git` and `brew`.
What was missing: `arm-none-eabi-gcc`, `picotool` and the Pico SDK.

### picotool

```sh
brew install picotool    # 2.3.1
```

### Arm GNU Toolchain

`brew install --cask gcc-arm-embedded` failed. The cask runs a `.pkg` installer, and that needs `sudo`, which cannot be entered from a non-interactive shell:

```
sudo: a terminal is required to read the password
```

The download was still in the Homebrew cache, so we extracted the package without `sudo`:

```sh
pkgutil --expand-full \
  ~/Library/Caches/Homebrew/downloads/*arm-gnu-toolchain-15.3.rel2-darwin-arm64-arm-none-eabi.pkg \
  ~/pico/tc-expand
mv ~/pico/tc-expand/Payload ~/pico/arm-gnu-toolchain
rm -rf ~/pico/tc-expand
xattr -dr com.apple.quarantine ~/pico/arm-gnu-toolchain
```

The toolchain now lives in `~/pico/arm-gnu-toolchain`. It is not on `PATH`, so the build points to it with `PICO_TOOLCHAIN_PATH`.

### Pico SDK

```sh
mkdir -p ~/pico && cd ~/pico
git clone --depth 1 -b 2.2.0 https://github.com/raspberrypi/pico-sdk.git
cd pico-sdk
git submodule update --init --depth 1 lib/tinyusb
```

Only the TinyUSB submodule was initialized. Other submodules, such as `btstack`, `cyw43-driver` and `lwip`, are not needed on the RP2040 without wireless.

## 3. Creating the test project

The test project lives in the repository root:

| File | Purpose |
|---|---|
| `CMakeLists.txt` | Sets `PICO_BOARD=seeed_xiao_rp2040`, builds `rgb_fade`, enables USB stdio and turns UART stdio off |
| `pico_sdk_import.cmake` | Copied from `pico-sdk/external/` |
| `ws2812.pio` | WS2812 PIO program, based on the pico-examples implementation |
| `main.c` | Cycles the hue of the on-board RGB LED and prints its state over USB serial |

Build:

```sh
export PICO_SDK_PATH=~/pico/pico-sdk
export PICO_TOOLCHAIN_PATH=~/pico/arm-gnu-toolchain
cmake -S . -B build -G Ninja
cmake --build build
```

The build output is `build/rgb_fade.uf2`, about 69 KB.

## 4. Flashing (and a misdiagnosis)

### What was tried

1. `picotool load -f -x build/rgb_fade.uf2`
   failed with `ERROR: Unable to locate reset interface on the device`. The factory firmware does not expose picotool's vendor reset interface.
2. A 1200 bps "touch": `stty -f /dev/cu.usbmodem101 1200`.
   After about 5 seconds there was still no `RPI-RP2` volume, and `picotool info` reported no BOOTSEL device. **We wrongly concluded that this had failed** and asked the user to press the B and R buttons.
3. A background loop polled `picotool info` for 5 minutes and timed out.
4. Checking `ioreg` then showed the board enumerated as `RP2 Boot` (PID `0x0003`), but in the state `!registered, !matched`, with no interfaces attached. macOS had not yet approved the new USB accessory.
5. The user approved the accessory. The device then became `registered, matched`, the `RPI-RP2` volume mounted, and `picotool load -x` flashed the firmware.

### What actually happened

The user never pressed the buttons. **The 1200 bps touch in step 2 had worked**: the board rebooted into BOOTSEL immediately. Evidence:

- `/dev/cu.usbmodem101` disappeared right after the touch.
- The `RP2 Boot` device kept the same IORegistry ID (`0x100014dca`) through every later check. It was never re-plugged or re-enumerated.

The only real obstacle was macOS's approval step for new USB accessories, which hid the BOOTSEL device from every tool. See [findings.md](findings.md#macos-usb-accessory-approval).

## 5. Verification

After flashing, the board re-enumerated as `Pico` (PID `0x000A`) on `/dev/cu.usbmodem101`. The serial output showed the hue cycling:

```
hue=0.601 rgb=(0,8,64)
hue=0.702 rgb=(2,0,64)
hue=0.802 rgb=(41,0,64)
hue=0.903 rgb=(64,0,20)
```

`picotool info` now detects that the device has a USB serial connection and suggests `-f`. Later flashes therefore need no button presses.

## 6. Relocation to `~/.pico-sdk` (2026-12-02)

The SDK and toolchain were moved out of `~/pico` into `~/.pico-sdk`, the layout the official Raspberry Pi Pico VS Code extension uses:

```sh
mv ~/pico/pico-sdk          ~/.pico-sdk/sdk/2.2.0
mv ~/pico/arm-gnu-toolchain ~/.pico-sdk/toolchain/15_3_Rel2
rmdir ~/pico
```

The paths in sections 2–3 above are the historical ones. Current paths are in [workflow.md](workflow.md). picotool still comes from Homebrew. `build/` was deleted and reconfigured, because CMake caches absolute paths.

Why not Homebrew: Pico SDK has no Homebrew package, and the `arm-none-eabi-gcc` formula ships without newlib, so it cannot build the SDK. The `gcc-arm-embedded` cask works, but its `.pkg` installer needs sudo.

## 7. Rebuild and reflash (2026-12-03)

The board was reconnected, this time through a different USB port, and came up as `Pico` on `/dev/cu.usbmodem2101` instead of `usbmodem101`. A clean rebuild with the `~/.pico-sdk` paths succeeded. `picotool load -f -x` then rebooted the board into BOOTSEL, flashed it and restarted it with no button presses and no accessory approval prompt. The serial output showed the hue cycling as before. The serial port name is not fixed, so [workflow.md](workflow.md) now looks it up with a glob.

## 8. Tester firmware replaces the test program (2026-12-03)

The `rgb_fade` test program (`main.c`, root `CMakeLists.txt`) was removed. The repository root now builds `midi_audio_tester` from `src/`. `ws2812.pio` moved to `src/` and drives the status LED. See [firmware.md](firmware.md). macOS attached its drivers to the new USB identity (`1209:0001`, "MIDI Audio Tester") within seconds of the first flash.

## 9. Renamed to NullSynth (2026-12-03)

The project was named NullSynth ("nullsynth" where lower case is needed). The USB product string became `NullSynth`, the CMake target and firmware image `nullsynth` (`build/nullsynth.uf2`), the host helper `tools/nullsynth.py` (was `tools/mat.py`), the manufacturer string `Keijiro` (was `Test Lab`), and the MIDI test markers `F0 7D "NullSynth <test> start/end" F7` (were `"MAT ..."`). The sections above keep the old names as they were at the time.
