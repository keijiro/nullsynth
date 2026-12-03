#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "pico/unique_id.h"
#include "tusb.h"
#include "usb_descriptors.h"

//----------------------------------------------------------------------------
// Device descriptor
//----------------------------------------------------------------------------

static tusb_desc_device_t desc_device = {
    .bLength            = sizeof(tusb_desc_device_t),
    .bDescriptorType    = TUSB_DESC_DEVICE,
    .bcdUSB             = 0x0201, // 2.01 so that hosts ask for the BOS descriptor
    .bDeviceClass       = TUSB_CLASS_MISC,
    .bDeviceSubClass    = MISC_SUBCLASS_COMMON,
    .bDeviceProtocol    = MISC_PROTOCOL_IAD,
    .bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
    .idVendor           = USB_VID,
    .idProduct          = 0x0001, // set by the profile
    .bcdDevice          = FW_VERSION_BCD,
    .iManufacturer      = STRID_MANUFACTURER,
    .iProduct           = STRID_PRODUCT,
    .iSerialNumber      = STRID_SERIAL,
    .bNumConfigurations = 1
};

//----------------------------------------------------------------------------
// Host OS guessing
//----------------------------------------------------------------------------
// Hosts disagree on the feedback endpoint format on Full Speed: macOS wants
// 10.14 in 3 bytes, Windows wants 16.16 in 4 bytes. The order in which the
// host asks for descriptors right after the device descriptor tells them
// apart (same heuristic as TinyUSB's uac2_speaker_fb example):
//   Windows: Device, Config, BOS, String
//   Linux:   Device, BOS, Config, String
//   macOS:   Device, String, Config/BOS

// The guess is frozen while the device is configured, so that a host
// re-reading descriptors later cannot change the feedback format mid-session.

static uint8_t os_req[2];
static int os_req_count;
static bool os_locked;
static host_os_t os_locked_value;

static void os_guess_reset(void) {
    if (!os_locked) os_req_count = 0;
}

static void os_guess_record(uint8_t type) {
    if (os_locked) return;
    if (os_req_count == 0 || (os_req_count == 1 && os_req[0] != type))
        os_req[os_req_count++] = type;
}

static host_os_t os_guess(void) {
    if (os_req_count < 2) return HOST_OS_UNKNOWN;
    if (os_req[0] == TUSB_DESC_BOS && os_req[1] == TUSB_DESC_CONFIGURATION) return HOST_OS_LINUX;
    if (os_req[0] == TUSB_DESC_CONFIGURATION && os_req[1] == TUSB_DESC_BOS) return HOST_OS_WINDOWS;
    if (os_req[0] == TUSB_DESC_STRING) return HOST_OS_MACOS;
    return HOST_OS_UNKNOWN;
}

host_os_t usb_desc_host_os(void) {
    return os_locked ? os_locked_value : os_guess();
}

void usb_desc_lock_host_os(bool lock) {
    if (lock && !os_locked) os_locked_value = os_guess();
    os_locked = lock;
}

const char* usb_desc_host_os_name(void) {
    switch (usb_desc_host_os()) {
        case HOST_OS_WINDOWS: return "windows";
        case HOST_OS_MACOS:   return "macos";
        case HOST_OS_LINUX:   return "linux";
        default:              return "unknown";
    }
}

uint8_t const* tud_descriptor_device_cb(void) {
    os_guess_reset();
    return (uint8_t const*)&desc_device;
}

//----------------------------------------------------------------------------
// UAC2 function (fixed part of the configuration)
//----------------------------------------------------------------------------

#define CH_CFG_STEREO (AUDIO_CHANNEL_CONFIG_FRONT_LEFT | AUDIO_CHANNEL_CONFIG_FRONT_RIGHT)
#define FU_MASTER_CTRL (AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_MUTE_POS | AUDIO_CTRL_RW << AUDIO_FEATURE_UNIT_CTRL_VOLUME_POS)
#define ISO_DATA_ASYNC ((uint8_t)TUSB_XFER_ISOCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_ASYNCHRONOUS | (uint8_t)TUSB_ISO_EP_ATT_DATA)

// Feedback endpoint size placeholder, patched per host OS at runtime
#define FB_EP_SIZE 4

#define AUDIO_OUT_ALT(_alt, _subslot, _bits, _epsize) \
    TUD_AUDIO_DESC_STD_AS_INT(ITF_AUDIO_STREAMING_OUT, _alt, 2, 0), \
    TUD_AUDIO_DESC_CS_AS_INT(UAC2_ENTITY_OUT_IT, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I, AUDIO_DATA_FORMAT_TYPE_I_PCM, AUDIO_N_CHANNELS, CH_CFG_STEREO, 0), \
    TUD_AUDIO_DESC_TYPE_I_FORMAT(_subslot, _bits), \
    TUD_AUDIO_DESC_STD_AS_ISO_EP(EP_AUDIO_OUT, ISO_DATA_ASYNC, _epsize, 1), \
    TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE, AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_MILLISEC, 1), \
    TUD_AUDIO_DESC_STD_AS_ISO_FB_EP(EP_AUDIO_FB, FB_EP_SIZE, 1)

#define AUDIO_IN_ALT(_alt, _subslot, _bits, _epsize) \
    TUD_AUDIO_DESC_STD_AS_INT(ITF_AUDIO_STREAMING_IN, _alt, 1, 0), \
    TUD_AUDIO_DESC_CS_AS_INT(UAC2_ENTITY_IN_OT, AUDIO_CTRL_NONE, AUDIO_FORMAT_TYPE_I, AUDIO_DATA_FORMAT_TYPE_I_PCM, AUDIO_N_CHANNELS, CH_CFG_STEREO, 0), \
    TUD_AUDIO_DESC_TYPE_I_FORMAT(_subslot, _bits), \
    TUD_AUDIO_DESC_STD_AS_ISO_EP(EP_AUDIO_IN, ISO_DATA_ASYNC, _epsize, 1), \
    TUD_AUDIO_DESC_CS_AS_ISO_EP(AUDIO_CS_AS_ISO_DATA_EP_ATT_NON_MAX_PACKETS_OK, AUDIO_CTRL_NONE, AUDIO_CS_AS_ISO_DATA_EP_LOCK_DELAY_UNIT_UNDEFINED, 0)

static const uint8_t desc_audio[] = {
    TUD_AUDIO_DESC_IAD(ITF_AUDIO_CONTROL, 3, STRID_AUDIO),
    TUD_AUDIO_DESC_STD_AC(ITF_AUDIO_CONTROL, 0, STRID_AUDIO),
    TUD_AUDIO_DESC_CS_AC(0x0200, AUDIO_FUNC_IO_BOX, AUDIO_DESC_AC_TOTAL_LEN, AUDIO_CS_AS_INTERFACE_CTRL_LATENCY_POS),
    TUD_AUDIO_DESC_CLK_SRC(UAC2_ENTITY_CLOCK, AUDIO_CLOCK_SOURCE_ATT_INT_PRO_CLK,
                           (AUDIO_CTRL_RW << AUDIO_CLOCK_SOURCE_CTRL_CLK_FRQ_POS) | (AUDIO_CTRL_R << AUDIO_CLOCK_SOURCE_CTRL_CLK_VAL_POS),
                           0, 0),
    // Host -> device
    TUD_AUDIO_DESC_INPUT_TERM(UAC2_ENTITY_OUT_IT, AUDIO_TERM_TYPE_USB_STREAMING, 0, UAC2_ENTITY_CLOCK,
                              AUDIO_N_CHANNELS, CH_CFG_STEREO, 0, 0, 0),
    TUD_AUDIO_DESC_FEATURE_UNIT_TWO_CHANNEL(UAC2_ENTITY_OUT_FU, UAC2_ENTITY_OUT_IT, FU_MASTER_CTRL, 0, 0, 0),
    TUD_AUDIO_DESC_OUTPUT_TERM(UAC2_ENTITY_OUT_OT, AUDIO_TERM_TYPE_OUT_GENERIC_SPEAKER, 0, UAC2_ENTITY_OUT_FU,
                               UAC2_ENTITY_CLOCK, 0, 0),
    // Device -> host
    TUD_AUDIO_DESC_INPUT_TERM(UAC2_ENTITY_IN_IT, AUDIO_TERM_TYPE_IN_GENERIC_MIC, 0, UAC2_ENTITY_CLOCK,
                              AUDIO_N_CHANNELS, CH_CFG_STEREO, 0, 0, 0),
    TUD_AUDIO_DESC_FEATURE_UNIT_TWO_CHANNEL(UAC2_ENTITY_IN_FU, UAC2_ENTITY_IN_IT, FU_MASTER_CTRL, 0, 0, 0),
    TUD_AUDIO_DESC_OUTPUT_TERM(UAC2_ENTITY_IN_OT, AUDIO_TERM_TYPE_USB_STREAMING, 0, UAC2_ENTITY_IN_FU,
                               UAC2_ENTITY_CLOCK, 0, 0),
    // Host -> device streaming interface
    TUD_AUDIO_DESC_STD_AS_INT(ITF_AUDIO_STREAMING_OUT, 0, 0, 0),
    AUDIO_OUT_ALT(AUDIO_ALT_16BIT, 2, 16, AUDIO_EP_SIZE_16BIT),
    AUDIO_OUT_ALT(AUDIO_ALT_24BIT, 3, 24, AUDIO_EP_SIZE_24BIT),
    // Device -> host streaming interface
    TUD_AUDIO_DESC_STD_AS_INT(ITF_AUDIO_STREAMING_IN, 0, 0, 0),
    AUDIO_IN_ALT(AUDIO_ALT_16BIT, 2, 16, AUDIO_EP_SIZE_16BIT),
    AUDIO_IN_ALT(AUDIO_ALT_24BIT, 3, 24, AUDIO_EP_SIZE_24BIT),
};

_Static_assert(sizeof(desc_audio) == AUDIO_DESC_LEN, "AUDIO_DESC_LEN mismatch");

//----------------------------------------------------------------------------
// CDC function (fixed part of the configuration)
//----------------------------------------------------------------------------

static const uint8_t desc_cdc[] = {
    TUD_CDC_DESCRIPTOR(ITF_CDC_CONTROL, STRID_CDC, EP_CDC_NOTIF, 8, EP_CDC_OUT, EP_CDC_IN, CFG_TUD_CDC_EP_BUFSIZE)
};

//----------------------------------------------------------------------------
// Configuration descriptor (assembled at runtime)
//----------------------------------------------------------------------------

static uint8_t desc_config[1024];
static uint16_t desc_config_len;

typedef struct {
    uint16_t pid;
    uint8_t ports;
    const char* names[MIDI_MAX_PORTS]; // NULL: the host's default name
} usb_profile_t;

static const usb_profile_t profiles[USB_PROFILE_COUNT] = {
    { 0x0001, 1, { NULL } },
    { 0x0002, 4, { "Test Port A", "Test Port B", "Test Port C", "Test Port D" } },
    { 0x0003, MIDI_MAX_PORTS, { NULL } },
    { 0x0004, 3, { "日本語ポート", "Ünïcödé Pört", "🎹 Keys ♪" } },
};

static uint8_t profile;
static uint8_t midi_port_count = 1;
static const char* const* midi_port_names = profiles[0].names;

static uint8_t* put(uint8_t* p, const void* src, size_t len) {
    memcpy(p, src, len);
    return p + len;
}

static uint8_t* put_bytes(uint8_t* p, int n, ...) {
    va_list ap;
    va_start(ap, n);
    for (int i = 0; i < n; i++) *p++ = (uint8_t)va_arg(ap, int);
    va_end(ap);
    return p;
}

// USB MIDI 1.0 function with one embedded/external jack pair per port
static uint8_t* put_midi(uint8_t* p, uint8_t ports) {
    const uint16_t ms_total = 7 + ports * TUD_MIDI_DESC_JACK_LEN + 2 * TUD_MIDI_DESC_EP_LEN(ports);

    // Interface association
    p = put_bytes(p, 8, 8, TUSB_DESC_INTERFACE_ASSOCIATION, ITF_MIDI_CONTROL, 2,
                  TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_CONTROL, AUDIO_FUNC_PROTOCOL_CODE_UNDEF, STRID_MIDI);
    // Audio control interface + header (UAC1)
    p = put_bytes(p, 9, 9, TUSB_DESC_INTERFACE, ITF_MIDI_CONTROL, 0, 0,
                  TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_CONTROL, AUDIO_FUNC_PROTOCOL_CODE_UNDEF, STRID_MIDI);
    p = put_bytes(p, 9, 9, TUSB_DESC_CS_INTERFACE, AUDIO_CS_AC_INTERFACE_HEADER, 0x00, 0x01, 9, 0, 1, ITF_MIDI_STREAMING);
    // MIDI streaming interface + header
    p = put_bytes(p, 9, 9, TUSB_DESC_INTERFACE, ITF_MIDI_STREAMING, 0, 2,
                  TUSB_CLASS_AUDIO, AUDIO_SUBCLASS_MIDI_STREAMING, AUDIO_FUNC_PROTOCOL_CODE_UNDEF, 0);
    p = put_bytes(p, 7, 7, TUSB_DESC_CS_INTERFACE, MIDI_CS_INTERFACE_HEADER, 0x00, 0x01,
                  ms_total & 0xff, ms_total >> 8);
    // Jacks
    for (uint8_t i = 1; i <= ports; i++) {
        // Unnamed ports (iJack = 0) get the host's default names
        const uint8_t s = midi_port_names[i - 1] ? STRID_MIDI_PORT_BASE + i - 1 : 0;
        const uint8_t jack[] = { TUD_MIDI_DESC_JACK_DESC(i, s) };
        p = put(p, jack, sizeof(jack));
    }
    // Bulk OUT endpoint, bound to the embedded IN jacks
    p = put_bytes(p, 9, 9, TUSB_DESC_ENDPOINT, EP_MIDI_OUT, TUSB_XFER_BULK, MIDI_EP_SIZE, 0, 0, 0, 0);
    p = put_bytes(p, 4, 4 + ports, TUSB_DESC_CS_ENDPOINT, MIDI_CS_ENDPOINT_GENERAL, ports);
    for (uint8_t i = 1; i <= ports; i++) *p++ = TUD_MIDI_JACKID_IN_EMB(i);
    // Bulk IN endpoint, bound to the embedded OUT jacks
    p = put_bytes(p, 9, 9, TUSB_DESC_ENDPOINT, EP_MIDI_IN, TUSB_XFER_BULK, MIDI_EP_SIZE, 0, 0, 0, 0);
    p = put_bytes(p, 4, 4 + ports, TUSB_DESC_CS_ENDPOINT, MIDI_CS_ENDPOINT_GENERAL, ports);
    for (uint8_t i = 1; i <= ports; i++) *p++ = TUD_MIDI_JACKID_OUT_EMB(i);
    return p;
}

// Rewrites wMaxPacketSize of every descriptor of the given endpoint
static void patch_ep_size(uint8_t ep_addr, uint16_t size) {
    for (uint16_t i = 0; i < desc_config_len; i += desc_config[i]) {
        if (desc_config[i] == 0) break;
        if (desc_config[i + 1] == TUSB_DESC_ENDPOINT && desc_config[i + 2] == ep_addr) {
            desc_config[i + 4] = size & 0xff;
            desc_config[i + 5] = size >> 8;
        }
    }
}

static void build_config(void) {
    uint8_t* p = desc_config + TUD_CONFIG_DESC_LEN;
    p = put(p, desc_audio, sizeof(desc_audio));
    p = put_midi(p, midi_port_count);
    p = put(p, desc_cdc, sizeof(desc_cdc));
    desc_config_len = (uint16_t)(p - desc_config);

    const uint8_t header[] = { TUD_CONFIG_DESCRIPTOR(1, ITF_TOTAL, 0, desc_config_len, 0x00, 100) };
    memcpy(desc_config, header, sizeof(header));
}

uint8_t const* tud_descriptor_configuration_cb(uint8_t index) {
    (void)index;
    os_guess_record(TUSB_DESC_CONFIGURATION);
    patch_ep_size(EP_AUDIO_FB, usb_desc_host_os() == HOST_OS_MACOS ? 3 : 4);
    return desc_config;
}

//----------------------------------------------------------------------------
// BOS descriptor (only the USB 2.0 extension; needed for OS guessing)
//----------------------------------------------------------------------------

static const uint8_t desc_bos[] = {
    TUD_BOS_DESCRIPTOR(TUD_BOS_DESC_LEN + 7, 1),
    7, TUSB_DESC_DEVICE_CAPABILITY, DEVICE_CAPABILITY_USB20_EXTENSION, 0x00, 0x00, 0x00, 0x00
};

uint8_t const* tud_descriptor_bos_cb(void) {
    os_guess_record(TUSB_DESC_BOS);
    return desc_bos;
}

//----------------------------------------------------------------------------
// String descriptors
//----------------------------------------------------------------------------

static char serial_str[2 * PICO_UNIQUE_BOARD_ID_SIZE_BYTES + 1];

const char* usb_desc_serial(void) {
    return serial_str;
}

static const char* string_for_index(uint8_t index) {
    switch (index) {
        case STRID_MANUFACTURER: return USB_MANUFACTURER;
        case STRID_PRODUCT:      return USB_PRODUCT;
        case STRID_SERIAL:       return serial_str;
        case STRID_AUDIO:        return USB_PRODUCT;
        case STRID_MIDI:         return USB_PRODUCT;
        case STRID_CDC:          return USB_PRODUCT " Control";
        default: break;
    }
    if (index >= STRID_MIDI_PORT_BASE && index < STRID_MIDI_PORT_BASE + midi_port_count)
        return midi_port_names[index - STRID_MIDI_PORT_BASE];
    return NULL;
}

// Decodes UTF-8 into UTF-16; code points outside the BMP become surrogate
// pairs. Returns the number of code units.
static size_t utf8_to_utf16(const char* s, uint16_t* out, size_t max) {
    const uint8_t* p = (const uint8_t*)s;
    size_t n = 0;
    while (*p && n < max) {
        uint32_t c = *p++;
        if (c >= 0xf0) {
            c = (c & 0x07) << 18;
            for (int shift = 12; shift >= 0 && (*p & 0xc0) == 0x80; shift -= 6) c |= (uint32_t)(*p++ & 0x3f) << shift;
            if (n + 2 > max) break;
            c -= 0x10000;
            out[n++] = (uint16_t)(0xd800 | (c >> 10));
            out[n++] = (uint16_t)(0xdc00 | (c & 0x3ff));
            continue;
        } else if (c >= 0xe0) {
            c = (c & 0x0f) << 12;
            if ((*p & 0xc0) == 0x80) c |= (uint32_t)(*p++ & 0x3f) << 6;
            if ((*p & 0xc0) == 0x80) c |= (uint32_t)(*p++ & 0x3f);
        } else if (c >= 0xc0) {
            c = (c & 0x1f) << 6;
            if ((*p & 0xc0) == 0x80) c |= (uint32_t)(*p++ & 0x3f);
        }
        out[n++] = (uint16_t)c;
    }
    return n;
}

uint16_t const* tud_descriptor_string_cb(uint8_t index, uint16_t langid) {
    (void)langid;
    static uint16_t buf[64];
    size_t count;

    os_guess_record(TUSB_DESC_STRING);

    if (index == STRID_LANGID) {
        buf[1] = 0x0409;
        count = 1;
    } else {
        const char* s = string_for_index(index);
        if (s == NULL) return NULL;
        count = utf8_to_utf16(s, buf + 1, TU_ARRAY_SIZE(buf) - 1);
    }

    buf[0] = (uint16_t)((TUSB_DESC_STRING << 8) | (2 * count + 2));
    return buf;
}

//----------------------------------------------------------------------------
// Initialization
//----------------------------------------------------------------------------

void usb_desc_set_profile(uint8_t index) {
    if (index >= USB_PROFILE_COUNT) return;
    profile = index;
    desc_device.idProduct = profiles[index].pid;
    midi_port_count = profiles[index].ports;
    midi_port_names = profiles[index].names;
    build_config();
}

uint8_t usb_desc_profile(void) {
    return profile;
}

uint16_t usb_desc_pid(void) {
    return desc_device.idProduct;
}

uint8_t usb_desc_midi_ports(void) {
    return midi_port_count;
}

void usb_desc_init(void) {
    pico_get_unique_board_id_string(serial_str, sizeof(serial_str));
    usb_desc_set_profile(0);
}
