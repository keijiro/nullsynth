# Building and Flashing NullSynth

Run the commands from the root of the repository.

## Building

```sh
export PICO_SDK_PATH=/path/to/pico-sdk
export PICO_TOOLCHAIN_PATH=/path/to/arm-gnu-toolchain   # if not on PATH

cmake -S . -B build -G Ninja
cmake --build build
```

The firmware is `build/nullsynth.uf2`.

The build targets the XIAO RP2040 by default. For another RP2040 board, pass the name of its [board definition] in the Pico SDK:

```sh
cmake -S . -B build -G Ninja -DPICO_BOARD=pico                    # Raspberry Pi Pico
cmake -S . -B build -G Ninja -DPICO_BOARD=waveshare_rp2040_zero   # Waveshare RP2040-Zero
```

[board definition]: https://github.com/raspberrypi/pico-sdk/tree/master/src/boards/include/boards

The only part of the firmware that depends on the board is the [status LED](usage.md#status-led). The board definition says which LED the board has, and the firmware uses an RGB LED (WS2812) if there is one, a plain LED otherwise, or none. To choose yourself, pass `-DNULLSYNTH_LED=ws2812`, `gpio` or `none`. Boards whose LED is driven through the wireless chip, such as the Pico W, get no status LED.

## Flashing

The first time, put the board into the bootloader by hand: hold the BOOTSEL button while you plug in the cable (on the XIAO RP2040, hold **B** and press **R**). The board appears as a drive named `RPI-RP2`. Then either load the firmware with picotool:

```sh
picotool load -x build/nullsynth.uf2
```

or copy the file onto the drive:

```sh
cp build/nullsynth.uf2 /Volumes/RPI-RP2/
```

Once NullSynth is running, you can update it without touching the board. Opening the serial port at 1200 bps and closing it restarts the device into the bootloader:

```sh
python3 tools/nullsynth.py --bootsel
sleep 2
picotool load -x build/nullsynth.uf2
```

`picotool load -f` does not work with NullSynth, because the firmware has no picotool reset interface. Use the 1200 bps touch instead.

On macOS, the system may ask you to allow the accessory when the board connects, both as NullSynth and in bootloader mode. Allow it, or picotool will not find the board.
