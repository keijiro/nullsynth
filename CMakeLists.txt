cmake_minimum_required(VERSION 3.13)

set(PICO_BOARD seeed_xiao_rp2040)
include(pico_sdk_import.cmake)

project(midi_audio_tester VERSION 0.1.0 LANGUAGES C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
pico_sdk_init()

add_executable(midi_audio_tester
    src/main.c
    src/usb_descriptors.c
    src/audio.c
    src/midi.c
    src/smf.c
    src/cmd.c
    src/gen.c
    src/led.c
    src/usbctl.c
    ${CMAKE_CURRENT_BINARY_DIR}/test_song.c
)

# The SMF played by "midi smf", embedded as a byte array
set(TEST_SONG ${CMAKE_CURRENT_LIST_DIR}/data/test_song.mid)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TEST_SONG})
file(READ ${TEST_SONG} TEST_SONG_HEX HEX)
string(REGEX REPLACE "(..)" "0x\\1," TEST_SONG_BYTES "${TEST_SONG_HEX}")
configure_file(src/test_song.c.in ${CMAKE_CURRENT_BINARY_DIR}/test_song.c @ONLY)

pico_generate_pio_header(midi_audio_tester ${CMAKE_CURRENT_LIST_DIR}/src/ws2812.pio)

target_include_directories(midi_audio_tester PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)

# bcdDevice carries the firmware version as 0xJJMN (major, minor, patch)
math(EXPR FW_VERSION_BCD
    "(${PROJECT_VERSION_MAJOR} << 8) | (${PROJECT_VERSION_MINOR} << 4) | ${PROJECT_VERSION_PATCH}"
    OUTPUT_FORMAT HEXADECIMAL)

target_compile_definitions(midi_audio_tester PRIVATE
    FW_VERSION="${PROJECT_VERSION}"
    FW_VERSION_BCD=${FW_VERSION_BCD}
)

target_compile_options(midi_audio_tester PRIVATE -Wall -Wextra -Wno-unused-parameter)

target_link_libraries(midi_audio_tester
    pico_stdlib
    pico_multicore
    pico_unique_id
    pico_bootrom
    pico_rand
    hardware_pio
    hardware_watchdog
    tinyusb_device
)

# The firmware defines its own USB device, so the SDK's USB stdio must stay off.
pico_enable_stdio_usb(midi_audio_tester 0)
pico_enable_stdio_uart(midi_audio_tester 0)
pico_add_extra_outputs(midi_audio_tester)
