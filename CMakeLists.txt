cmake_minimum_required(VERSION 3.13)

# Any RP2040 board works; the XIAO RP2040 is the default and the tested one.
# Override with -DPICO_BOARD=<board>.
if(NOT DEFINED PICO_BOARD AND NOT DEFINED ENV{PICO_BOARD})
    set(PICO_BOARD seeed_xiao_rp2040)
endif()

# Status LED: auto (from the board definition), ws2812, gpio or none
set(NULLSYNTH_LED auto CACHE STRING "Status LED type: auto, ws2812, gpio or none")
set_property(CACHE NULLSYNTH_LED PROPERTY STRINGS auto ws2812 gpio none)

# The clip played by default: a QOA file made by tools/make_clip.py
set(NULLSYNTH_CLIP ${CMAKE_CURRENT_LIST_DIR}/data/default_clip.qoa CACHE FILEPATH "QOA clip to embed")
include(pico_sdk_import.cmake)

project(nullsynth VERSION 0.3.0 LANGUAGES C CXX ASM)
set(CMAKE_C_STANDARD 11)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
pico_sdk_init()

if(NOT PICO_PLATFORM STREQUAL "rp2040")
    message(FATAL_ERROR "NullSynth supports RP2040 boards only (PICO_PLATFORM is ${PICO_PLATFORM})")
endif()
if(NOT NULLSYNTH_LED MATCHES "^(auto|ws2812|gpio|none)$")
    message(FATAL_ERROR "NULLSYNTH_LED must be auto, ws2812, gpio or none")
endif()
string(TOUPPER ${NULLSYNTH_LED} NULLSYNTH_LED_UPPER)

# The clip is embedded with .incbin. Configuring again when it changes
# re-checks it, and OBJECT_DEPENDS re-assembles clip.S.
get_filename_component(NULLSYNTH_CLIP_PATH ${NULLSYNTH_CLIP} ABSOLUTE BASE_DIR ${CMAKE_CURRENT_LIST_DIR})
if(NOT EXISTS ${NULLSYNTH_CLIP_PATH})
    message(FATAL_ERROR "Clip not found: ${NULLSYNTH_CLIP_PATH}\nMake one with tools/make_clip.py")
endif()
file(READ ${NULLSYNTH_CLIP_PATH} NULLSYNTH_CLIP_MAGIC LIMIT 4 HEX)
if(NOT NULLSYNTH_CLIP_MAGIC STREQUAL "716f6166") # "qoaf"
    message(FATAL_ERROR "Not a QOA file: ${NULLSYNTH_CLIP_PATH}\nMake one with tools/make_clip.py")
endif()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${NULLSYNTH_CLIP_PATH})
configure_file(src/clip.S.in ${CMAKE_CURRENT_BINARY_DIR}/clip.S @ONLY)
set_source_files_properties(${CMAKE_CURRENT_BINARY_DIR}/clip.S PROPERTIES OBJECT_DEPENDS ${NULLSYNTH_CLIP_PATH})

add_executable(nullsynth
    src/main.c
    src/usb_descriptors.c
    src/audio.c
    src/midi.c
    src/smf.c
    src/cmd.c
    src/gen.c
    src/clip.c
    src/resample.c
    src/led.c
    src/usbctl.c
    ${CMAKE_CURRENT_BINARY_DIR}/test_song.c
    ${CMAKE_CURRENT_BINARY_DIR}/clip.S
)

# The SMF played by "midi smf", embedded as a byte array
set(TEST_SONG ${CMAKE_CURRENT_LIST_DIR}/data/test_song.mid)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${TEST_SONG})
file(READ ${TEST_SONG} TEST_SONG_HEX HEX)
string(REGEX REPLACE "(..)" "0x\\1," TEST_SONG_BYTES "${TEST_SONG_HEX}")
configure_file(src/test_song.c.in ${CMAKE_CURRENT_BINARY_DIR}/test_song.c @ONLY)

pico_generate_pio_header(nullsynth ${CMAKE_CURRENT_LIST_DIR}/src/ws2812.pio)

target_include_directories(nullsynth PRIVATE ${CMAKE_CURRENT_LIST_DIR}/src)

# bcdDevice carries the firmware version as 0xJJMN (major, minor, patch)
math(EXPR FW_VERSION_BCD
    "(${PROJECT_VERSION_MAJOR} << 8) | (${PROJECT_VERSION_MINOR} << 4) | ${PROJECT_VERSION_PATCH}"
    OUTPUT_FORMAT HEXADECIMAL)

target_compile_definitions(nullsynth PRIVATE
    FW_VERSION="${PROJECT_VERSION}"
    FW_VERSION_BCD=${FW_VERSION_BCD}
    NULLSYNTH_LED_${NULLSYNTH_LED_UPPER}=1
)

target_compile_options(nullsynth PRIVATE -Wall -Wextra -Wno-unused-parameter)

target_link_libraries(nullsynth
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
pico_enable_stdio_usb(nullsynth 0)
pico_enable_stdio_uart(nullsynth 0)
pico_add_extra_outputs(nullsynth)
