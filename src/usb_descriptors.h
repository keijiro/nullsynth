#pragma once

#include <stdbool.h>
#include <stdint.h>

//----------------------------------------------------------------------------
// Device identity
//----------------------------------------------------------------------------

// pid.codes test VID and test PIDs (0x0001-0x0010). These PIDs are not
// unique: they are for in-house testing only and must not be used on a device
// that is redistributed, sold or manufactured. Each profile (MIDI port layout)
// has its own PID, because Windows caches descriptors per VID/PID.
#define USB_VID 0x1209

#define USB_MANUFACTURER "Test Lab"
#define USB_PRODUCT      "MIDI Audio Tester"

//----------------------------------------------------------------------------
// Interfaces and endpoints
//----------------------------------------------------------------------------

enum {
    ITF_AUDIO_CONTROL = 0,
    ITF_AUDIO_STREAMING_OUT, // host -> device ("speaker")
    ITF_AUDIO_STREAMING_IN,  // device -> host ("microphone")
    ITF_MIDI_CONTROL,
    ITF_MIDI_STREAMING,
    ITF_CDC_CONTROL,
    ITF_CDC_DATA,
    ITF_TOTAL
};

#define EP_AUDIO_OUT  0x01
#define EP_AUDIO_IN   0x81
#define EP_AUDIO_FB   0x82
#define EP_MIDI_OUT   0x03
#define EP_MIDI_IN    0x83
#define EP_CDC_NOTIF  0x84
#define EP_CDC_OUT    0x05
#define EP_CDC_IN     0x85

//----------------------------------------------------------------------------
// String indices
//----------------------------------------------------------------------------

enum {
    STRID_LANGID = 0,
    STRID_MANUFACTURER,
    STRID_PRODUCT,
    STRID_SERIAL,
    STRID_AUDIO,
    STRID_MIDI,
    STRID_CDC,
    STRID_MIDI_PORT_BASE // one string per MIDI port follows
};

//----------------------------------------------------------------------------
// UAC2 topology
//----------------------------------------------------------------------------

// Clock source shared by both directions
#define UAC2_ENTITY_CLOCK         0x04
// Host -> device path: USB streaming IT -> FU -> speaker OT
#define UAC2_ENTITY_OUT_IT        0x01
#define UAC2_ENTITY_OUT_FU        0x02
#define UAC2_ENTITY_OUT_OT        0x03
// Device -> host path: microphone IT -> FU -> USB streaming OT
#define UAC2_ENTITY_IN_IT         0x11
#define UAC2_ENTITY_IN_FU         0x12
#define UAC2_ENTITY_IN_OT         0x13

#define AUDIO_N_CHANNELS          2
#define AUDIO_MAX_SAMPLE_RATE     48000

// Alternate settings of both streaming interfaces:
//   1: 16-bit samples in 2-byte subslots
//   2: 24-bit samples in 3-byte subslots
#define AUDIO_ALT_16BIT           1
#define AUDIO_ALT_24BIT           2
#define AUDIO_N_ALTS              2

// Largest packet: one extra sample over the nominal rate, 3-byte subslots
#define AUDIO_EP_SIZE_16BIT       (((AUDIO_MAX_SAMPLE_RATE + 999) / 1000 + 1) * 2 * AUDIO_N_CHANNELS)
#define AUDIO_EP_SIZE_24BIT       (((AUDIO_MAX_SAMPLE_RATE + 999) / 1000 + 1) * 3 * AUDIO_N_CHANNELS)
#define AUDIO_EP_SIZE_MAX         AUDIO_EP_SIZE_24BIT

#define AUDIO_DESC_AC_TOTAL_LEN (TUD_AUDIO_DESC_CLK_SRC_LEN \
    + TUD_AUDIO_DESC_INPUT_TERM_LEN + TUD_AUDIO_DESC_FEATURE_UNIT_TWO_CHANNEL_LEN + TUD_AUDIO_DESC_OUTPUT_TERM_LEN \
    + TUD_AUDIO_DESC_INPUT_TERM_LEN + TUD_AUDIO_DESC_FEATURE_UNIT_TWO_CHANNEL_LEN + TUD_AUDIO_DESC_OUTPUT_TERM_LEN)

#define AUDIO_DESC_OUT_ALT_LEN (TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_CS_AS_INT_LEN \
    + TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN + TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN \
    + TUD_AUDIO_DESC_STD_AS_ISO_FB_EP_LEN)

#define AUDIO_DESC_IN_ALT_LEN (TUD_AUDIO_DESC_STD_AS_INT_LEN + TUD_AUDIO_DESC_CS_AS_INT_LEN \
    + TUD_AUDIO_DESC_TYPE_I_FORMAT_LEN + TUD_AUDIO_DESC_STD_AS_ISO_EP_LEN + TUD_AUDIO_DESC_CS_AS_ISO_EP_LEN)

#define AUDIO_DESC_LEN (TUD_AUDIO_DESC_IAD_LEN + TUD_AUDIO_DESC_STD_AC_LEN + TUD_AUDIO_DESC_CS_AC_LEN \
    + AUDIO_DESC_AC_TOTAL_LEN \
    + TUD_AUDIO_DESC_STD_AS_INT_LEN + AUDIO_N_ALTS * AUDIO_DESC_OUT_ALT_LEN \
    + TUD_AUDIO_DESC_STD_AS_INT_LEN + AUDIO_N_ALTS * AUDIO_DESC_IN_ALT_LEN)

//----------------------------------------------------------------------------
// MIDI
//----------------------------------------------------------------------------

#define MIDI_MAX_PORTS 8
#define MIDI_EP_SIZE   64

//----------------------------------------------------------------------------
// Host OS guess (needed for the feedback endpoint format on Full Speed)
//----------------------------------------------------------------------------

typedef enum {
    HOST_OS_UNKNOWN = 0,
    HOST_OS_WINDOWS,
    HOST_OS_MACOS,
    HOST_OS_LINUX
} host_os_t;

void usb_desc_init(void);

// Profiles: MIDI port count and names, each with its own PID
#define USB_PROFILE_COUNT 4
// Takes effect at the next enumeration (call while disconnected)
void usb_desc_set_profile(uint8_t profile);
uint8_t usb_desc_profile(void);
uint16_t usb_desc_pid(void);
uint8_t usb_desc_midi_ports(void);
host_os_t usb_desc_host_os(void);
// Freezes the guess while configured (called on mount, released on unmount)
void usb_desc_lock_host_os(bool lock);
const char* usb_desc_host_os_name(void);
const char* usb_desc_serial(void);
