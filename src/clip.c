#include <string.h>

#include "clip.h"
#include "hardware/regs/addressmap.h"
#include "pico.h"

// The clip, placed in flash by clip.S (generated from src/clip.S.in)
extern const uint8_t nullsynth_clip[];
extern const uint8_t nullsynth_clip_end[];

//----------------------------------------------------------------------------
// QOA format (https://qoaformat.org, reference implementation qoa.h)
//----------------------------------------------------------------------------
// File:  "qoaf", samples per channel (u32), then frames.
// Frame: channels (u8), rate (u24), samples per channel (u16), frame size
//        (u16); per channel the LMS state (4 x s16 history, 4 x s16 weights);
//        then up to 256 slices per channel, interleaved by channel. Every
//        frame but the last holds 256 x 20 samples per channel.
// Slice: 64 bits: a 4-bit scale factor and 20 3-bit quantized residuals.
// All values are big endian.

#define QOA_SLICE_LEN        20
#define QOA_SLICES_PER_FRAME 256
#define QOA_FRAME_LEN        (QOA_SLICE_LEN * QOA_SLICES_PER_FRAME)
#define QOA_MAX_CHANNELS     2

// Residual for each scale factor and quantized value:
// round(scalefactor * {0.75, -0.75, 2.5, -2.5, 4.5, -4.5, 7, -7}), ties away
// from zero, with scalefactor = round((sf + 1) ^ 2.75). In RAM, like
// decode_slice(): both are used for every sample.
static const int16_t __not_in_flash("clip_data") dequant[16][8] = {
    {    1,    -1,    3,    -3,    5,    -5,     7,     -7 },
    {    5,    -5,   18,   -18,   32,   -32,    49,    -49 },
    {   16,   -16,   53,   -53,   95,   -95,   147,   -147 },
    {   34,   -34,  113,  -113,  203,  -203,   315,   -315 },
    {   63,   -63,  210,  -210,  378,  -378,   588,   -588 },
    {  104,  -104,  345,  -345,  621,  -621,   966,   -966 },
    {  158,  -158,  528,  -528,  950,  -950,  1477,  -1477 },
    {  228,  -228,  760,  -760, 1368, -1368,  2128,  -2128 },
    {  316,  -316, 1053, -1053, 1895, -1895,  2947,  -2947 },
    {  422,  -422, 1405, -1405, 2529, -2529,  3934,  -3934 },
    {  548,  -548, 1828, -1828, 3290, -3290,  5117,  -5117 },
    {  696,  -696, 2320, -2320, 4176, -4176,  6496,  -6496 },
    {  868,  -868, 2893, -2893, 5207, -5207,  8099,  -8099 },
    { 1064, -1064, 3548, -3548, 6386, -6386,  9933,  -9933 },
    { 1286, -1286, 4288, -4288, 7718, -7718, 12005, -12005 },
    { 1536, -1536, 5120, -5120, 9216, -9216, 14336, -14336 },
};

typedef struct {
    int32_t history[4];
    int32_t weights[4];
} lms_t;

static uint32_t be16(const uint8_t* p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t be24(const uint8_t* p) { return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
static uint32_t be32(const uint8_t* p) { return (be16(p) << 16) | be16(p + 2); }

static uint32_t frame_size(uint8_t channels, uint32_t samples) {
    const uint32_t slices = (samples + QOA_SLICE_LEN - 1) / QOA_SLICE_LEN;
    return 8 + 16 * channels + 8 * slices * channels;
}

//----------------------------------------------------------------------------
// State
//----------------------------------------------------------------------------

static struct {
    bool valid;
    const uint8_t* data;
    const uint8_t* end;
    uint8_t channels;
    uint32_t rate;
    uint32_t length;

    // Decoder (core1)
    const uint8_t* frame;    // current QOA frame
    const uint8_t* slices;   // its first slice
    uint32_t frame_len;      // samples per channel in the frame
    uint32_t frame_pos;      // samples per channel decoded from the frame
    uint32_t slice_index;    // next slice (per channel) in the frame
    lms_t lms[QOA_MAX_CHANNELS];

    // One decoded slice per channel, as stereo frames
    int16_t buf[QOA_SLICE_LEN][2];
    uint32_t buf_len, buf_pos;
} clip;

//----------------------------------------------------------------------------
// Checks
//----------------------------------------------------------------------------

// Walks every frame header. Decoding can then trust them.
static bool check_clip(void) {
    const uint8_t* p = clip.data;
    if (clip.end - p < 16 || memcmp(p, "qoaf", 4) != 0) return false;
    clip.length = be32(p + 4);
    clip.channels = p[8];
    clip.rate = be24(p + 9);
    if (clip.length == 0) return false;
    if (clip.channels < 1 || clip.channels > QOA_MAX_CHANNELS) return false;
    if (clip.rate != 44100 && clip.rate != 48000) return false;

    uint32_t total = 0;
    for (p += 8; p < clip.end;) {
        if (clip.end - p < 8) return false;
        const uint32_t samples = be16(p + 4);
        const uint32_t size = be16(p + 6);
        if (p[0] != clip.channels || be24(p + 1) != clip.rate) return false;
        if (samples == 0 || samples > QOA_FRAME_LEN) return false;
        if (size != frame_size(clip.channels, samples) || size > (uint32_t)(clip.end - p)) return false;
        total += samples;
        p += size;
    }
    return total == clip.length;
}

//----------------------------------------------------------------------------
// Decoder
//----------------------------------------------------------------------------

static void load_frame(const uint8_t* p) {
    clip.frame = p;
    clip.frame_len = be16(p + 4);
    clip.frame_pos = 0;
    clip.slice_index = 0;
    p += 8;
    for (uint32_t c = 0; c < clip.channels; c++, p += 16) {
        for (int i = 0; i < 4; i++) {
            clip.lms[c].history[i] = (int16_t)be16(p + 2 * i);
            clip.lms[c].weights[i] = (int16_t)be16(p + 8 + 2 * i);
        }
    }
    clip.slices = p;
}

// Decodes n samples of one slice into out (stride 2). The arithmetic is
// the reference decoder's; the prediction sum wraps at 32 bits, as in
// tools/make_clip.py.
static void __no_inline_not_in_flash_func(decode_slice)(const uint8_t* p, lms_t* lms, int16_t* out, uint32_t n) {
    uint32_t hi = be32(p), lo = be32(p + 4);
    const int16_t* dq = dequant[hi >> 28];
    hi = (hi << 4) | (lo >> 28);
    lo <<= 4;

    int32_t h0 = lms->history[0], h1 = lms->history[1], h2 = lms->history[2], h3 = lms->history[3];
    int32_t w0 = lms->weights[0], w1 = lms->weights[1], w2 = lms->weights[2], w3 = lms->weights[3];

    for (uint32_t i = 0; i < n; i++) {
        const uint32_t sum = (uint32_t)w0 * (uint32_t)h0 + (uint32_t)w1 * (uint32_t)h1
                           + (uint32_t)w2 * (uint32_t)h2 + (uint32_t)w3 * (uint32_t)h3;
        const int32_t prediction = (int32_t)sum >> 13;
        const int32_t residual = dq[hi >> 29];
        hi = (hi << 3) | (lo >> 29);
        lo <<= 3;

        int32_t s = prediction + residual;
        if ((uint32_t)(s + 32768) > 65535) s = s < 0 ? -32768 : 32767;
        out[2 * i] = (int16_t)s;

        // Sign-sign LMS update
        const int32_t delta = residual >> 4;
        w0 += h0 < 0 ? -delta : delta;
        w1 += h1 < 0 ? -delta : delta;
        w2 += h2 < 0 ? -delta : delta;
        w3 += h3 < 0 ? -delta : delta;
        h0 = h1;
        h1 = h2;
        h2 = h3;
        h3 = s;
    }

    lms->history[0] = h0; lms->history[1] = h1; lms->history[2] = h2; lms->history[3] = h3;
    lms->weights[0] = w0; lms->weights[1] = w1; lms->weights[2] = w2; lms->weights[3] = w3;
}

// Decodes the next slice of every channel into the buffer, moving to the
// next frame, or back to the first one, when the current frame is done
static void decode_next(void) {
    if (clip.frame_pos == clip.frame_len) {
        const uint8_t* next = clip.frame + frame_size(clip.channels, clip.frame_len);
        load_frame(next < clip.end ? next : clip.data + 8);
    }

    uint32_t n = clip.frame_len - clip.frame_pos;
    if (n > QOA_SLICE_LEN) n = QOA_SLICE_LEN;

    const uint8_t* p = clip.slices + 8 * clip.slice_index * clip.channels;
    for (uint32_t c = 0; c < clip.channels; c++, p += 8)
        decode_slice(p, &clip.lms[c], &clip.buf[0][c], n);
    if (clip.channels == 1)
        for (uint32_t i = 0; i < n; i++) clip.buf[i][1] = clip.buf[i][0];

    clip.slice_index++;
    clip.frame_pos += n;
    clip.buf_len = n;
    clip.buf_pos = 0;
}

//----------------------------------------------------------------------------
// Public API
//----------------------------------------------------------------------------

void clip_init(void) {
    memset(&clip, 0, sizeof(clip));
    // Read through the XIP cache without allocating in it: the clip streams
    // through once per pass and would otherwise keep evicting the code that
    // both cores run from flash
    const uintptr_t alias = XIP_NOALLOC_BASE - XIP_BASE;
    clip.data = (const uint8_t*)((uintptr_t)nullsynth_clip + alias);
    clip.end = (const uint8_t*)((uintptr_t)nullsynth_clip_end + alias);
    clip.valid = check_clip();
    if (!clip.valid) clip.rate = 0;
    clip_rewind();
}

void clip_get_info(clip_info_t* info) {
    info->valid = clip.valid;
    info->rate = clip.valid ? clip.rate : 0;
    info->channels = clip.valid ? clip.channels : 0;
    info->length = clip.valid ? clip.length : 0;
    info->bytes = (uint32_t)(clip.end - clip.data);
}

void clip_rewind(void) {
    clip.buf_len = clip.buf_pos = 0;
    if (clip.valid) load_frame(clip.data + 8);
}

void clip_read(int16_t* frames, uint32_t n) {
    if (!clip.valid) {
        memset(frames, 0, n * 2 * sizeof(int16_t));
        return;
    }
    while (n > 0) {
        if (clip.buf_pos == clip.buf_len) decode_next();
        uint32_t k = clip.buf_len - clip.buf_pos;
        if (k > n) k = n;
        memcpy(frames, clip.buf[clip.buf_pos], k * 2 * sizeof(int16_t));
        frames += 2 * k;
        n -= k;
        clip.buf_pos += k;
    }
}
