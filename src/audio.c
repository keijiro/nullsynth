#include <string.h>

#include "audio.h"
#include "gen.h"
#include "hardware/structs/usb.h"
#include "pico/platform.h"
#include "stats.h"
#include "tusb.h"
#include "usb_descriptors.h"

//----------------------------------------------------------------------------
// State
//----------------------------------------------------------------------------

static const uint32_t sample_rates[] = { 44100, 48000 };

#define VOLUME_MIN (-60 * 256) // 1/256 dB units
#define VOLUME_MAX 0
#define VOLUME_RES 256

#define MAX_PACKET_FRAMES (AUDIO_MAX_SAMPLE_RATE / 1000 + 1)

enum { FU_OUT = 0, FU_IN = 1 };

static struct {
    uint32_t rate;
    gen_audio_signal_t signal;
    uint8_t out_alt, in_alt;
    bool mute[2];
    int16_t volume[2];

    // Explicit feedback (16.16 samples per frame)
    uint32_t fb_value;
    volatile bool fb_dirty;

    // Device -> host stream
    uint32_t in_acc;       // fractional frame accumulator, in mHz*ms units
    uint32_t in_rate_mhz;  // device clock in mHz
    bool in_restart;
    uint16_t in_last_frame;

    // Host -> device stream
    bool out_restart;
    uint16_t out_last_frame;
} st;

static uint16_t usb_frame_number(void) {
    return (uint16_t)(usb_hw->sof_rd & USB_SOF_RD_BITS);
}

static uint8_t bytes_per_sample(uint8_t alt) {
    return alt == AUDIO_ALT_24BIT ? 3 : 2;
}

static void update_clock(void) {
    st.in_rate_mhz = st.rate * 1000;
    st.fb_value = (uint32_t)((((uint64_t)st.rate << 16) + 500) / 1000);
    st.fb_dirty = true;
    st.in_restart = true;
}

//----------------------------------------------------------------------------
// Public API
//----------------------------------------------------------------------------

void audio_init(void) {
    memset(&st, 0, sizeof(st));
    st.rate = 48000;
    st.signal = GEN_AUDIO_SWEEP;
    update_clock();
    gen_audio_configure(st.rate, st.signal);
}

void audio_set_default(void) {
    st.signal = GEN_AUDIO_SWEEP;
    gen_audio_configure(st.rate, st.signal);
}

bool audio_is_streaming(void) {
    return st.out_alt != 0 || st.in_alt != 0;
}

void audio_get_status(audio_status_t* s) {
    s->sample_rate = st.rate;
    s->out_alt = st.out_alt;
    s->in_alt = st.in_alt;
    s->out_bits = st.out_alt ? (st.out_alt == AUDIO_ALT_24BIT ? 24 : 16) : 0;
    s->in_bits = st.in_alt ? (st.in_alt == AUDIO_ALT_24BIT ? 24 : 16) : 0;
    s->out_mute = st.mute[FU_OUT];
    s->in_mute = st.mute[FU_IN];
    s->out_volume = st.volume[FU_OUT];
    s->in_volume = st.volume[FU_IN];
    s->feedback = st.fb_value;
}

void audio_task(void) {
    // The first feedback value has to be sent after TinyUSB has finished
    // setting up the interface (it decides on the format correction last).
    if (st.out_alt != 0 && st.fb_dirty) {
        st.fb_dirty = false;
        tud_audio_fb_set(st.fb_value);
    }
}

//----------------------------------------------------------------------------
// Clock source requests
//----------------------------------------------------------------------------

static bool clock_get_request(uint8_t rhport, audio_control_request_t const* req) {
    if (req->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ) {
        if (req->bRequest == AUDIO_CS_REQ_CUR) {
            audio_control_cur_4_t cur = { .bCur = (int32_t)tu_htole32(st.rate) };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const*)req, &cur, sizeof(cur));
        }
        if (req->bRequest == AUDIO_CS_REQ_RANGE) {
            audio_control_range_4_n_t(TU_ARRAY_SIZE(sample_rates)) range = {
                .wNumSubRanges = tu_htole16(TU_ARRAY_SIZE(sample_rates))
            };
            for (size_t i = 0; i < TU_ARRAY_SIZE(sample_rates); i++) {
                range.subrange[i].bMin = (int32_t)sample_rates[i];
                range.subrange[i].bMax = (int32_t)sample_rates[i];
                range.subrange[i].bRes = 0;
            }
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const*)req, &range, sizeof(range));
        }
    } else if (req->bControlSelector == AUDIO_CS_CTRL_CLK_VALID && req->bRequest == AUDIO_CS_REQ_CUR) {
        audio_control_cur_1_t valid = { .bCur = 1 };
        return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const*)req, &valid, sizeof(valid));
    }
    return false;
}

static bool clock_set_request(audio_control_request_t const* req, uint8_t const* buf) {
    TU_VERIFY(req->bRequest == AUDIO_CS_REQ_CUR);
    TU_VERIFY(req->bControlSelector == AUDIO_CS_CTRL_SAM_FREQ);
    TU_VERIFY(req->wLength == sizeof(audio_control_cur_4_t));

    const uint32_t rate = (uint32_t)((audio_control_cur_4_t const*)buf)->bCur;
    bool supported = false;
    for (size_t i = 0; i < TU_ARRAY_SIZE(sample_rates); i++) supported |= (rate == sample_rates[i]);
    TU_VERIFY(supported);

    if (rate != st.rate) {
        st.rate = rate;
        g_stats.rate_changes++;
        update_clock();
        gen_audio_configure(st.rate, st.signal);
    }
    return true;
}

//----------------------------------------------------------------------------
// Feature unit requests (master mute and volume only; stored, not applied)
//----------------------------------------------------------------------------

static int fu_index(uint8_t entity) {
    if (entity == UAC2_ENTITY_OUT_FU) return FU_OUT;
    if (entity == UAC2_ENTITY_IN_FU) return FU_IN;
    return -1;
}

static bool fu_get_request(uint8_t rhport, audio_control_request_t const* req, int fu) {
    TU_VERIFY(req->bChannelNumber == 0);
    if (req->bControlSelector == AUDIO_FU_CTRL_MUTE && req->bRequest == AUDIO_CS_REQ_CUR) {
        audio_control_cur_1_t cur = { .bCur = st.mute[fu] };
        return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const*)req, &cur, sizeof(cur));
    }
    if (req->bControlSelector == AUDIO_FU_CTRL_VOLUME) {
        if (req->bRequest == AUDIO_CS_REQ_CUR) {
            audio_control_cur_2_t cur = { .bCur = (int16_t)tu_htole16(st.volume[fu]) };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const*)req, &cur, sizeof(cur));
        }
        if (req->bRequest == AUDIO_CS_REQ_RANGE) {
            audio_control_range_2_n_t(1) range = {
                .wNumSubRanges = tu_htole16(1),
                .subrange[0] = { .bMin = tu_htole16(VOLUME_MIN), .bMax = tu_htole16(VOLUME_MAX), .bRes = tu_htole16(VOLUME_RES) }
            };
            return tud_audio_buffer_and_schedule_control_xfer(rhport, (tusb_control_request_t const*)req, &range, sizeof(range));
        }
    }
    return false;
}

static bool fu_set_request(audio_control_request_t const* req, uint8_t const* buf, int fu) {
    TU_VERIFY(req->bChannelNumber == 0);
    TU_VERIFY(req->bRequest == AUDIO_CS_REQ_CUR);
    if (req->bControlSelector == AUDIO_FU_CTRL_MUTE) {
        TU_VERIFY(req->wLength == sizeof(audio_control_cur_1_t));
        st.mute[fu] = ((audio_control_cur_1_t const*)buf)->bCur != 0;
        return true;
    }
    if (req->bControlSelector == AUDIO_FU_CTRL_VOLUME) {
        TU_VERIFY(req->wLength == sizeof(audio_control_cur_2_t));
        st.volume[fu] = ((audio_control_cur_2_t const*)buf)->bCur;
        return true;
    }
    return false;
}

//----------------------------------------------------------------------------
// TinyUSB audio callbacks
//----------------------------------------------------------------------------

bool tud_audio_get_req_entity_cb(uint8_t rhport, tusb_control_request_t const* p_request) {
    audio_control_request_t const* req = (audio_control_request_t const*)p_request;
    if (req->bEntityID == UAC2_ENTITY_CLOCK) return clock_get_request(rhport, req);
    const int fu = fu_index(req->bEntityID);
    if (fu >= 0) return fu_get_request(rhport, req, fu);
    return false;
}

bool tud_audio_set_req_entity_cb(uint8_t rhport, tusb_control_request_t const* p_request, uint8_t* buf) {
    (void)rhport;
    audio_control_request_t const* req = (audio_control_request_t const*)p_request;
    if (req->bEntityID == UAC2_ENTITY_CLOCK) return clock_set_request(req, buf);
    const int fu = fu_index(req->bEntityID);
    if (fu >= 0) return fu_set_request(req, buf, fu);
    return false;
}

bool tud_audio_set_itf_cb(uint8_t rhport, tusb_control_request_t const* p_request) {
    (void)rhport;
    const uint8_t itf = tu_u16_low(tu_le16toh(p_request->wIndex));
    const uint8_t alt = tu_u16_low(tu_le16toh(p_request->wValue));
    g_stats.alt_changes++;
    if (itf == ITF_AUDIO_STREAMING_OUT) {
        st.out_alt = alt;
        st.out_restart = true;
        if (alt != 0) st.fb_dirty = true;
    } else if (itf == ITF_AUDIO_STREAMING_IN) {
        st.in_alt = alt;
        st.in_restart = true;
    }
    return true;
}

// Revokes a buffer the host never collected. TinyUSB keeps ISO endpoints
// allocated across alternate settings without closing them in the RP2040
// driver, so a buffer armed before the stream stopped still has AVAILABLE
// set, and the next transfer on the endpoint panics ("was already
// available"). Clearing the buffer control register avoids that.
static void iso_ep_abort(uint8_t ep_addr) {
    const uint8_t num = tu_edpt_number(ep_addr);
    const bool in = tu_edpt_dir(ep_addr) == TUSB_DIR_IN;
    const uint32_t mask = 1u << (2 * num + (in ? 0 : 1));
    io_rw_32* buf_ctrl = in ? &usb_dpram->ep_buf_ctrl[num].in : &usb_dpram->ep_buf_ctrl[num].out;

    // EP_ABORT only exists from RP2040-B2 on
    const bool can_abort = rp2040_chip_version() >= 2;
    if (can_abort) {
        hw_set_bits(&usb_hw->abort, mask);
        while ((usb_hw->abort_done & mask) != mask) tight_loop_contents();
    }
    *buf_ctrl = 0;
    if (can_abort) {
        hw_clear_bits(&usb_hw->abort_done, mask);
        hw_clear_bits(&usb_hw->abort, mask);
    }
}

// Called before the endpoints of a streaming interface are replaced
bool tud_audio_set_itf_close_EP_cb(uint8_t rhport, tusb_control_request_t const* p_request) {
    (void)rhport;
    const uint8_t itf = tu_u16_low(tu_le16toh(p_request->wIndex));
    if (itf == ITF_AUDIO_STREAMING_IN) {
        iso_ep_abort(EP_AUDIO_IN);
    } else if (itf == ITF_AUDIO_STREAMING_OUT) {
        iso_ep_abort(EP_AUDIO_OUT);
        iso_ep_abort(EP_AUDIO_FB);
    }
    return true;
}

void tud_audio_feedback_params_cb(uint8_t func_id, uint8_t alt_itf, audio_feedback_params_t* param) {
    (void)func_id;
    (void)alt_itf;
    // The application sets the value itself through tud_audio_fb_set()
    param->method = AUDIO_FEEDBACK_METHOD_DISABLED;
    param->sample_freq = st.rate;
}

bool tud_audio_feedback_format_correction_cb(uint8_t func_id) {
    (void)func_id;
    // macOS expects the 10.14 format in 3 bytes on Full Speed
    return usb_desc_host_os() == HOST_OS_MACOS;
}

// Device -> host: called when the previous packet has gone out; queues the
// samples for the next USB frame.
bool tud_audio_tx_done_pre_load_cb(uint8_t rhport, uint8_t func_id, uint8_t ep_in, uint8_t cur_alt_setting) {
    (void)rhport;
    (void)func_id;
    (void)ep_in;

    const uint16_t frame = usb_frame_number();
    if (st.in_restart) {
        st.in_restart = false;
        st.in_acc = 0;
    } else {
        const uint16_t gap = (frame - st.in_last_frame) & USB_SOF_RD_BITS;
        if (gap > 1) g_stats.in_missed += gap - 1;
    }
    st.in_last_frame = frame;

    // Frames for this packet at the device clock rate
    st.in_acc += st.in_rate_mhz;
    uint32_t n = st.in_acc / 1000000;
    st.in_acc -= n * 1000000;
    if (n > MAX_PACKET_FRAMES) n = MAX_PACKET_FRAMES;

    static int32_t frames[MAX_PACKET_FRAMES * AUDIO_N_CHANNELS];
    bool pending;
    const uint32_t got = gen_audio_pop(frames, n, &pending);
    if (got < n) {
        memset(&frames[got * AUDIO_N_CHANNELS], 0, (n - got) * AUDIO_N_CHANNELS * sizeof(int32_t));
        if (!pending) g_stats.in_underruns++;
    }

    static uint8_t packet[AUDIO_EP_SIZE_MAX];
    uint8_t* p = packet;
    if (bytes_per_sample(cur_alt_setting) == 3) {
        for (uint32_t i = 0; i < n * AUDIO_N_CHANNELS; i++) {
            const uint32_t s = (uint32_t)frames[i];
            *p++ = (uint8_t)(s >> 8);
            *p++ = (uint8_t)(s >> 16);
            *p++ = (uint8_t)(s >> 24);
        }
    } else {
        for (uint32_t i = 0; i < n * AUDIO_N_CHANNELS; i++) {
            const uint32_t s = (uint32_t)frames[i];
            *p++ = (uint8_t)(s >> 16);
            *p++ = (uint8_t)(s >> 24);
        }
    }
    tud_audio_write(packet, (uint16_t)(p - packet));

    g_stats.in_packets++;
    g_stats.in_frames += n;
    return true;
}

// Host -> device: the packet is in the endpoint FIFO by now
bool tud_audio_rx_done_post_read_cb(uint8_t rhport, uint16_t n_bytes_received, uint8_t func_id, uint8_t ep_out, uint8_t cur_alt_setting) {
    (void)rhport;
    (void)func_id;
    (void)ep_out;

    const uint16_t frame = usb_frame_number();
    if (st.out_restart) {
        st.out_restart = false;
    } else {
        const uint16_t gap = (frame - st.out_last_frame) & USB_SOF_RD_BITS;
        if (gap > 1) g_stats.out_gaps += gap - 1;
    }
    st.out_last_frame = frame;

    static uint8_t packet[AUDIO_EP_SIZE_MAX];
    const uint16_t n = tud_audio_read(packet, TU_MIN(n_bytes_received, sizeof(packet)));

    const uint32_t frame_bytes = bytes_per_sample(cur_alt_setting) * AUDIO_N_CHANNELS;
    g_stats.out_packets++;
    g_stats.out_frames += n / frame_bytes;
    if (n == 0) g_stats.out_empty++;
    if (n % frame_bytes) g_stats.out_misaligned++;

    // Default behaviour: the data is discarded
    return true;
}
