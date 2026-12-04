#include <math.h>
#include <string.h>

#include "clip.h"
#include "gen.h"
#include "hardware/sync.h"
#include "pico/multicore.h"
#include "pico/rand.h"
#include "pico/stdlib.h"
#include "resample.h"

//----------------------------------------------------------------------------
// Default behaviour parameters
//----------------------------------------------------------------------------

// Audio is generated in blocks of this many frames
#define AUDIO_BLOCK       16

// Amplitude of the tones: -6 dBFS
#define TONE_SHIFT        1

// Random MIDI: note on/off pairs and CCs on channel 1
#define MIDI_CHANNEL      0
#define MIDI_INTERVAL_MIN 50     // ms between events
#define MIDI_INTERVAL_MAX 500
#define MIDI_LENGTH_MIN   50     // note length in ms
#define MIDI_LENGTH_MAX   500
#define MIDI_NOTE_MIN     36
#define MIDI_NOTE_MAX     96
#define MIDI_MAX_NOTES    8

//----------------------------------------------------------------------------
// Shared state between cores
//----------------------------------------------------------------------------

#define AUDIO_RING_FRAMES 1024   // power of two
#define MIDI_QUEUE_SIZE   256    // power of two

static int32_t audio_ring[AUDIO_RING_FRAMES][2];
static volatile uint32_t audio_w, audio_r;      // free-running indices

static volatile uint32_t cfg_req_seq, cfg_ack_seq;
static volatile uint32_t cfg_rate = 48000;
static volatile gen_audio_signal_t cfg_signal = GEN_AUDIO_CLIP;
static volatile uint32_t cfg_tone_hz[2] = { 1000, 1500 };
static volatile uint32_t cfg_flush_point;       // audio_w when the config was applied
static uint32_t consumer_seq;                   // core0 only
static bool consumer_priming;                   // core0 only: refilling after a flush

#define PRIME_FRAMES 128 // frames buffered after a flush before output resumes

static uint32_t midi_queue[MIDI_QUEUE_SIZE];
static volatile uint32_t midi_w, midi_r;
static volatile bool midi_enable_req = true;
static volatile bool midi_active;               // core1: pattern running or releasing
static volatile uint32_t midi_drops;

static volatile uint32_t heartbeat;

//----------------------------------------------------------------------------
// Core0 API
//----------------------------------------------------------------------------

uint32_t gen_heartbeat(void) {
    return heartbeat;
}

void gen_audio_configure(uint32_t sample_rate, gen_audio_signal_t signal) {
    cfg_rate = sample_rate;
    cfg_signal = signal;
    __dmb();
    cfg_req_seq = cfg_req_seq + 1;
}

void gen_audio_set_tones(uint32_t left_hz, uint32_t right_hz) {
    cfg_tone_hz[0] = left_hz;
    cfg_tone_hz[1] = right_hz;
}

uint32_t gen_audio_pop(int32_t* frames, uint32_t n, bool* pending) {
    const uint32_t ack = cfg_ack_seq;
    __dmb();
    if (ack != consumer_seq) {
        if (ack != cfg_req_seq) { // core1 has not caught up with the latest request
            *pending = true;
            return 0;
        }
        // Drop everything generated before the change (never move backwards)
        const uint32_t flush = cfg_flush_point;
        if ((int32_t)(flush - audio_r) > 0) audio_r = flush;
        consumer_seq = ack;
        consumer_priming = true;
    }
    *pending = (cfg_req_seq != consumer_seq);
    if (*pending) return 0;

    const uint32_t r = audio_r;
    const uint32_t avail = audio_w - r;
    __dmb();
    if (consumer_priming) {
        if (avail < PRIME_FRAMES) {
            *pending = true;
            return 0;
        }
        consumer_priming = false;
    }
    if (n > avail) n = avail;
    for (uint32_t i = 0; i < n; i++) {
        const uint32_t idx = (r + i) & (AUDIO_RING_FRAMES - 1);
        frames[2 * i + 0] = audio_ring[idx][0];
        frames[2 * i + 1] = audio_ring[idx][1];
    }
    __dmb();
    audio_r = r + n;
    return n;
}

void gen_midi_enable(bool enable) {
    midi_enable_req = enable;
}

bool gen_midi_idle(void) {
    if (midi_enable_req || midi_active) return false;
    __dmb(); // core1 queues the last note-offs before it clears midi_active
    return midi_w == midi_r;
}

bool gen_midi_peek(uint8_t packet[4]) {
    const uint32_t r = midi_r;
    if (midi_w == r) return false;
    __dmb();
    memcpy(packet, &midi_queue[r & (MIDI_QUEUE_SIZE - 1)], 4);
    return true;
}

void gen_midi_pop(void) {
    __dmb();
    midi_r = midi_r + 1;
}

uint32_t gen_midi_drops(void) {
    return midi_drops;
}

//----------------------------------------------------------------------------
// Core1: random numbers
//----------------------------------------------------------------------------

static uint32_t rng_state;

static uint32_t rng_next(void) {
    uint32_t x = rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return rng_state = x;
}

static uint32_t rng_range(uint32_t lo, uint32_t hi) { // inclusive
    return lo + rng_next() % (hi - lo + 1);
}

//----------------------------------------------------------------------------
// Core1: audio generation
//----------------------------------------------------------------------------

#define SINE_BITS 10
#define SINE_SIZE (1 << SINE_BITS)

static int32_t sine_table[SINE_SIZE + 1]; // Q23, with a guard entry

static void sine_table_init(void) {
    for (int i = 0; i <= SINE_SIZE; i++)
        sine_table[i] = (int32_t)lrintf(sinf(2.0f * (float)M_PI * i / SINE_SIZE) * 8388607.0f);
}

// Q23 sine of a Q32 phase, linear interpolation
static inline int32_t sine_q23(uint32_t phase) {
    const uint32_t idx = phase >> (32 - SINE_BITS);
    const int32_t frac = (int32_t)((phase >> (32 - SINE_BITS - 15)) & 0x7fff);
    const int32_t a = sine_table[idx], b = sine_table[idx + 1];
    return a + (((b - a) * frac) >> 15);
}

// The clip plays at its own rate as it is, and at the other rate through
// the resampler, which gen_init() prepares for it
typedef enum { CLIP_SILENT, CLIP_NATIVE, CLIP_RESAMPLED } clip_path_t;

static uint32_t clip_rate;          // 0 if the clip is not valid
static uint32_t clip_resample_rate; // rate the resampler was built for (0: none)

static struct {
    uint32_t rate;
    gen_audio_signal_t signal;
    clip_path_t clip_path;
    uint32_t tone_phase[2], tone_inc[2];
} au;

static void audio_apply_config(void) {
    au.rate = cfg_rate;
    au.signal = cfg_signal;

    // The clip starts from the beginning on every configuration change
    au.clip_path = CLIP_SILENT;
    if (au.signal == GEN_AUDIO_CLIP) {
        clip_rewind();
        if (clip_rate != 0 && au.rate == clip_rate) {
            au.clip_path = CLIP_NATIVE;
        } else if (clip_resample_rate != 0 && au.rate == clip_resample_rate) {
            resample_start(clip_read);
            au.clip_path = CLIP_RESAMPLED;
        }
    }

    for (int c = 0; c < 2; c++) {
        au.tone_phase[c] = 0;
        au.tone_inc[c] = (uint32_t)(((uint64_t)cfg_tone_hz[c] << 32) / au.rate);
    }
}

// Generates one block of frames into the ring if there is room. audio_w
// only moves in whole blocks, so a block never wraps around the ring.
static void audio_fill(void) {
    const uint32_t w = audio_w;
    if (AUDIO_RING_FRAMES - (w - audio_r) < AUDIO_BLOCK) return;

    int32_t (*const out)[2] = &audio_ring[w & (AUDIO_RING_FRAMES - 1)];
    if (au.signal == GEN_AUDIO_CLIP && au.clip_path == CLIP_NATIVE) {
        int16_t pcm[AUDIO_BLOCK][2];
        clip_read(&pcm[0][0], AUDIO_BLOCK);
        for (int i = 0; i < AUDIO_BLOCK; i++) {
            out[i][0] = (int32_t)((uint32_t)(int32_t)pcm[i][0] << 16); // 16-bit -> Q31, unchanged
            out[i][1] = (int32_t)((uint32_t)(int32_t)pcm[i][1] << 16);
        }
    } else if (au.signal == GEN_AUDIO_CLIP && au.clip_path == CLIP_RESAMPLED) {
        resample_run(out, AUDIO_BLOCK);
    } else if (au.signal == GEN_AUDIO_TONES) {
        for (int i = 0; i < AUDIO_BLOCK; i++) {
            out[i][0] = sine_q23(au.tone_phase[0]) * (256 >> TONE_SHIFT); // Q23 -> Q31 with gain
            out[i][1] = sine_q23(au.tone_phase[1]) * (256 >> TONE_SHIFT);
            au.tone_phase[0] += au.tone_inc[0];
            au.tone_phase[1] += au.tone_inc[1];
        }
    } else {
        memset(out, 0, AUDIO_BLOCK * sizeof(*out));
    }

    __dmb();
    audio_w = w + AUDIO_BLOCK;
}

//----------------------------------------------------------------------------
// Core1: MIDI pattern
//----------------------------------------------------------------------------

static struct {
    bool enabled;
    uint64_t next_us;
    struct { bool active; uint8_t note; uint64_t off_us; } notes[MIDI_MAX_NOTES];
} mp;

static uint32_t midi_space(void) {
    return MIDI_QUEUE_SIZE - (midi_w - midi_r);
}

static bool midi_push(uint8_t cin, uint8_t b0, uint8_t b1, uint8_t b2) {
    if (midi_space() == 0) return false;
    const uint8_t pkt[4] = { cin, b0, b1, b2 }; // cable 0
    memcpy(&midi_queue[midi_w & (MIDI_QUEUE_SIZE - 1)], pkt, 4);
    __dmb();
    midi_w = midi_w + 1;
    return true;
}

static bool midi_note_off(uint8_t note) {
    return midi_push(0x8, 0x80 | MIDI_CHANNEL, note, 0x40);
}

// Sends note-offs for notes that are due (or all of them). Returns true when
// no note is left sounding.
static bool midi_release(uint64_t now, bool all) {
    bool clear = true;
    for (int i = 0; i < MIDI_MAX_NOTES; i++) {
        if (!mp.notes[i].active) continue;
        if ((all || now >= mp.notes[i].off_us) && midi_note_off(mp.notes[i].note))
            mp.notes[i].active = false;
        clear &= !mp.notes[i].active;
    }
    return clear;
}

static void midi_event(uint64_t now) {
    if (rng_range(0, 9) < 7) {
        // Note on, only if a slot is free and the note-off is likely to fit
        int slot = -1;
        for (int i = 0; i < MIDI_MAX_NOTES; i++)
            if (!mp.notes[i].active) { slot = i; break; }
        if (slot < 0 || midi_space() < 2) { midi_drops++; return; }
        const uint8_t note = (uint8_t)rng_range(MIDI_NOTE_MIN, MIDI_NOTE_MAX);
        const uint8_t vel = (uint8_t)rng_range(1, 127);
        midi_push(0x9, 0x90 | MIDI_CHANNEL, note, vel);
        mp.notes[slot].active = true;
        mp.notes[slot].note = note;
        mp.notes[slot].off_us = now + 1000ull * rng_range(MIDI_LENGTH_MIN, MIDI_LENGTH_MAX);
    } else {
        static const uint8_t ccs[] = { 1, 7, 10, 11, 74 };
        const uint8_t cc = ccs[rng_range(0, sizeof(ccs) - 1)];
        if (!midi_push(0xb, 0xb0 | MIDI_CHANNEL, cc, (uint8_t)rng_range(0, 127))) midi_drops++;
    }
}

static void midi_step(void) {
    const uint64_t now = time_us_64();
    if (midi_enable_req) {
        if (!mp.enabled) {
            mp.enabled = true;
            mp.next_us = now + 1000ull * rng_range(MIDI_INTERVAL_MIN, MIDI_INTERVAL_MAX);
        }
        midi_release(now, false);
        if (now >= mp.next_us) {
            midi_event(now);
            mp.next_us = now + 1000ull * rng_range(MIDI_INTERVAL_MIN, MIDI_INTERVAL_MAX);
        }
    } else if (mp.enabled) {
        if (midi_release(now, true)) mp.enabled = false;
    }
    __dmb();
    midi_active = mp.enabled;
}

//----------------------------------------------------------------------------
// Core1 main loop
//----------------------------------------------------------------------------

static void core1_main(void) {
    uint32_t seq = cfg_ack_seq;
    audio_apply_config();
    for (;;) {
        heartbeat = heartbeat + 1;

        const uint32_t req = cfg_req_seq;
        if (req != seq) {
            __dmb();
            seq = req;
            audio_apply_config();
            cfg_flush_point = audio_w;
            __dmb();
            cfg_ack_seq = seq;
        }

        audio_fill();
        midi_step();
    }
}

void gen_init(void) {
    rng_state = get_rand_32() | 1;
    sine_table_init();

    // The device streams at 44.1 or 48 kHz; the clip is made for one of
    // them, and the resampler covers the other
    clip_init();
    clip_info_t info;
    clip_get_info(&info);
    if (info.valid) {
        clip_rate = info.rate;
        const uint32_t other = info.rate == 48000 ? 44100 : 48000;
        if (resample_init(info.rate, other)) clip_resample_rate = other;
    }
}

void gen_launch(void) {
    multicore_launch_core1(core1_main);
}
