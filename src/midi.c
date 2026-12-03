#include <string.h>

#include "cmd.h"
#include "gen.h"
#include "midi.h"
#include "pico/stdlib.h"
#include "smf.h"
#include "stats.h"
#include "tusb.h"

// Embedded song (data/test_song.mid, converted at configure time)
extern const uint8_t test_song_mid[];
extern const uint32_t test_song_mid_size;

//----------------------------------------------------------------------------
// Output queue
//----------------------------------------------------------------------------

// Test output goes through this queue so that a message is only started when
// all of its packets fit, and so that nothing is dropped while the host is
// slow: the tests stop producing when the queue is full.

#define TXQ_SIZE 256 // packets, power of two

static uint32_t txq[TXQ_SIZE];
static uint32_t txq_w, txq_r;

static uint32_t txq_space(void) {
    return TXQ_SIZE - (txq_w - txq_r);
}

static bool txq_empty(void) {
    return txq_w == txq_r;
}

static void txq_push(const uint8_t packet[4]) {
    memcpy(&txq[txq_w & (TXQ_SIZE - 1)], packet, 4);
    txq_w++;
}

static void txq_push4(uint8_t cin, uint8_t b0, uint8_t b1, uint8_t b2) {
    const uint8_t packet[4] = { cin, b0, b1, b2 }; // cable 0
    txq_push(packet);
}

static void txq_drain(void) {
    while (!txq_empty()) {
        const uint8_t* packet = (const uint8_t*)&txq[txq_r & (TXQ_SIZE - 1)];
        if (!tud_midi_mounted())
            g_stats.midi_tx_drops++;
        else if (tud_midi_packet_write(packet))
            g_stats.midi_tx_packets++;
        else
            break;
        txq_r++;
    }
}

// Channel voice message (status 0x80-0xEF)
static void push_channel(uint8_t status, uint8_t d1, uint8_t d2) {
    txq_push4(status >> 4, status, d1, d2);
}

// System real-time message
static void push_realtime(uint8_t status) {
    txq_push4(0xf, status, 0, 0);
}

// SysEx packetizer: three bytes per packet (CIN 4); the packet with F7 uses
// CIN 5, 6 or 7 for one, two or three bytes
static uint8_t sx_buf[3];
static uint32_t sx_len;

static void sysex_byte(uint8_t b) {
    sx_buf[sx_len++] = b;
    if (b == 0xf7 || sx_len == 3) {
        const uint8_t cin = (b == 0xf7) ? (uint8_t)(0x4 + sx_len) : 0x4;
        txq_push4(cin, sx_buf[0], sx_len > 1 ? sx_buf[1] : 0, sx_len > 2 ? sx_buf[2] : 0);
        sx_len = 0;
    }
}

static uint32_t sysex_packets(uint32_t n_bytes) {
    return (n_bytes + 2) / 3;
}

// Marker framing the output of the generated tests:
// F0 7D "NullSynth <test> <what>" F7 (7D = non-commercial manufacturer ID)
#define MARKER_MAX_PACKETS 10

static void push_marker(const char* test, const char* what) {
    sysex_byte(0xf0);
    sysex_byte(0x7d);
    for (const char* s = "NullSynth "; *s; s++) sysex_byte((uint8_t)*s);
    for (const char* s = test; *s; s++) sysex_byte((uint8_t)*s);
    sysex_byte(' ');
    for (const char* s = what; *s; s++) sysex_byte((uint8_t)*s);
    sysex_byte(0xf7);
}

//----------------------------------------------------------------------------
// Default behaviour
//----------------------------------------------------------------------------

static void discard_input(void) {
    uint8_t packet[4];
    while (tud_midi_packet_read(packet)) g_stats.midi_rx_packets++;
}

// Forwards the core1 pattern. When the host is not reading, the TinyUSB
// FIFO fills up and the packets wait in the generator queue. Test output
// still in the queue goes first, so the pattern never overtakes an end marker.
static void forward_generator(void) {
    if (!txq_empty()) return;
    uint8_t packet[4];
    while (gen_midi_peek(packet)) {
        if (!tud_midi_mounted()) {
            g_stats.midi_tx_drops++;
        } else if (tud_midi_packet_write(packet)) {
            g_stats.midi_tx_packets++;
        } else {
            break;
        }
        gen_midi_pop();
    }
}

//----------------------------------------------------------------------------
// Test state
//----------------------------------------------------------------------------

typedef enum {
    PH_DEFAULT,  // default behaviour
    PH_PREPARE,  // generator off, waiting for its last note-offs to go out
    PH_RUN,      // test running
    PH_FINISH,   // queueing the cleanup and the end marker
} phase_t;

static const char* const test_names[] = { "default", "echo", "sweep", "smf", "flood" };

static struct {
    // Request from the command interface. req_seq changes on every request,
    // so that repeating the running test restarts it.
    midi_test_t req_test;
    uint32_t req_param;
    uint32_t req_seq;

    phase_t phase;
    midi_test_t test;
    uint32_t param;
    uint32_t seq;
    bool completed;        // ended by itself, not stopped or replaced
    uint64_t start_us;
    uint32_t index;        // sweep, flood: next packet
    uint32_t pushed_base;  // txq_w after the start marker
    uint32_t packets;      // packets between the markers
    int finish_step;
    uint32_t cleanup_pos;
} m;

//----------------------------------------------------------------------------
// Sweep: per channel 1-16, in order
//   CC controller 0-119 with value = controller number     120
//   CC 1 values 0-127, then 0                              129
//   pitch bend 0, 128, ..., 16256, 16383, then 8192        130
//   channel pressure 0-127, then 0                         129
//   poly key pressure notes 0-127 with pressure = note     128
//   poly key pressure note 60 values 0-127, then 0         129
//----------------------------------------------------------------------------

#define SWEEP_PER_CHANNEL 765
#define SWEEP_TOTAL       (16 * SWEEP_PER_CHANNEL)

static bool sweep_packet(uint32_t i, uint8_t packet[4]) {
    if (i >= SWEEP_TOTAL) return false;
    const uint8_t ch = (uint8_t)(i / SWEEP_PER_CHANNEL);
    uint32_t k = i % SWEEP_PER_CHANNEL;
    uint8_t status, d1, d2;
    if (k < 120) {
        status = 0xb0; d1 = (uint8_t)k; d2 = (uint8_t)k;
    } else if ((k -= 120) < 129) {
        status = 0xb0; d1 = 1; d2 = (k < 128) ? (uint8_t)k : 0;
    } else if ((k -= 129) < 130) {
        const uint32_t v = (k < 128) ? k * 128 : (k == 128) ? 16383 : 8192;
        status = 0xe0; d1 = v & 0x7f; d2 = (uint8_t)(v >> 7);
    } else if ((k -= 130) < 129) {
        status = 0xd0; d1 = (k < 128) ? (uint8_t)k : 0; d2 = 0;
    } else if ((k -= 129) < 128) {
        status = 0xa0; d1 = (uint8_t)k; d2 = (uint8_t)k;
    } else {
        k -= 128;
        status = 0xa0; d1 = 60; d2 = (k < 128) ? (uint8_t)k : 0;
    }
    packet[0] = status >> 4;
    packet[1] = status | ch;
    packet[2] = d1;
    packet[3] = d2;
    return true;
}

static bool run_sweep(void) {
    const uint64_t now = time_us_64();
    uint8_t packet[4];
    while (txq_space() > 0) {
        if (!sweep_packet(m.index, packet)) return false;
        if (m.param && now < m.start_us + (uint64_t)m.index * m.param) break;
        txq_push(packet);
        m.index++;
    }
    return true;
}

//----------------------------------------------------------------------------
// Flood: packet i is a pitch bend on channel (i >> 14) & 15 with value
// i & 0x3fff, so the host can check order and loss
//----------------------------------------------------------------------------

static bool run_flood(void) {
    while (txq_space() > 0) {
        if (m.index >= m.param) return false;
        const uint32_t i = m.index++;
        push_channel(0xe0 | ((i >> 14) & 15), i & 0x7f, (i >> 7) & 0x7f);
    }
    return true;
}

//----------------------------------------------------------------------------
// Echo: every packet goes back unchanged (cable number and CIN included).
// The input is read only while the queue has room, so a slow host is
// throttled through NAKs on the OUT endpoint instead of losing data.
//----------------------------------------------------------------------------

static void run_echo(void) {
    uint8_t packet[4];
    while (txq_space() > 0 && tud_midi_packet_read(packet)) {
        g_stats.midi_rx_packets++;
        txq_push(packet);
    }
}

//----------------------------------------------------------------------------
// SMF player: Start, then 24 clocks per quarter note following the tempo
// map, the song's events, and Stop at the end of the longest track
//----------------------------------------------------------------------------

static struct {
    bool valid;
    bool started;
    smf_t smf;
    smf_event_t ev;          // next event, not sent yet
    uint32_t tempo;          // microseconds per quarter note
    uint64_t seg_us;         // song time of the last tempo change
    uint64_t seg_t24;        // its position in ticks * 24
    uint64_t clock_n;        // next clock; its position is clock_n * division
    uint8_t notes[16][16];   // sounding notes, one bit per note
} sp;

// Song time of a position given in ticks * 24, so that clocks (division / 24
// ticks apart) need no fractions
static uint64_t smf_time_us(uint64_t t24) {
    return sp.seg_us + (t24 - sp.seg_t24) * sp.tempo / ((uint64_t)sp.smf.division * 24);
}

static void smf_begin(void) {
    memset(&sp, 0, sizeof(sp));
    sp.valid = smf_open(&sp.smf, test_song_mid, test_song_mid_size);
    sp.tempo = 500000; // 120 BPM until the first tempo event
    if (sp.valid) smf_next(&sp.smf, &sp.ev);
}

static void smf_track_note(uint8_t status, uint8_t note, uint8_t velocity) {
    const uint8_t ch = status & 15, bit = (uint8_t)(1 << (note & 7));
    if ((status & 0xf0) == 0x90 && velocity > 0)
        sp.notes[ch][note >> 3] |= bit;
    else if ((status & 0xf0) == 0x80 || (status & 0xf0) == 0x90)
        sp.notes[ch][note >> 3] &= (uint8_t)~bit;
}

static bool run_smf(void) {
    if (!sp.valid) return false;
    if (!sp.started) {
        if (txq_space() == 0) return true;
        push_realtime(0xfa); // Start; song time 0 is m.start_us
        sp.started = true;
    }
    const uint64_t now = time_us_64() - m.start_us;
    for (;;) {
        const uint64_t clock_t24 = sp.clock_n * sp.smf.division;
        const uint64_t ev_t24 = (uint64_t)sp.ev.tick * 24;
        // Clocks go first at equal positions, and stop at the song's end
        const bool clock = (sp.ev.kind == SMF_EV_END) ? clock_t24 < ev_t24 : clock_t24 <= ev_t24;
        if (smf_time_us(clock ? clock_t24 : ev_t24) > now) return true;

        if (clock) {
            if (txq_space() == 0) return true;
            push_realtime(0xf8);
            sp.clock_n++;
            continue;
        }

        switch (sp.ev.kind) {
        case SMF_EV_TEMPO:
            sp.seg_us = smf_time_us(ev_t24);
            sp.seg_t24 = ev_t24;
            sp.tempo = sp.ev.tempo;
            break;
        case SMF_EV_MIDI:
            if (txq_space() == 0) return true;
            push_channel(sp.ev.msg[0], sp.ev.msg[1], sp.ev.msg[2]);
            smf_track_note(sp.ev.msg[0], sp.ev.msg[1], sp.ev.msg[2]);
            break;
        case SMF_EV_SYSEX: {
            // F7 escapes and SysEx longer than the queue are skipped. A
            // payload without the final F7 gets one.
            const bool closed = sp.ev.len > 0 && sp.ev.data[sp.ev.len - 1] == 0xf7;
            const uint32_t n = sysex_packets(1 + sp.ev.len + (closed ? 0 : 1));
            if (sp.ev.sysex_f0 && n <= TXQ_SIZE - MARKER_MAX_PACKETS) {
                if (txq_space() < n) return true;
                sysex_byte(0xf0);
                for (uint32_t i = 0; i < sp.ev.len; i++) sysex_byte(sp.ev.data[i]);
                if (!closed) sysex_byte(0xf7);
            }
            break;
        }
        case SMF_EV_END:
            return false;
        }
        smf_next(&sp.smf, &sp.ev);
    }
}

// Releases sounding notes and sends Stop. Returns false while the queue is
// too full to finish.
static bool smf_cleanup(void) {
    for (; m.cleanup_pos < 16 * 128; m.cleanup_pos++) {
        const uint8_t ch = (uint8_t)(m.cleanup_pos >> 7), note = (uint8_t)(m.cleanup_pos & 127);
        if (!(sp.notes[ch][note >> 3] & (1 << (note & 7)))) continue;
        if (txq_space() == 0) return false;
        push_channel(0x80 | ch, note, 0x40);
        sp.notes[ch][note >> 3] &= (uint8_t)~(1 << (note & 7));
    }
    if (sp.started) {
        if (txq_space() == 0) return false;
        push_realtime(0xfc);
        sp.started = false;
    }
    return true;
}

//----------------------------------------------------------------------------
// Test sequencing
//----------------------------------------------------------------------------

static void begin_test(void) {
    m.test = m.req_test;
    m.param = m.req_param;
    m.seq = m.req_seq;
    m.phase = PH_RUN;
    m.completed = false;
    m.index = 0;
    m.finish_step = 0;
    m.cleanup_pos = 0;
    if (m.test != MIDI_TEST_ECHO) push_marker(test_names[m.test], "start");
    m.pushed_base = txq_w;
    if (m.test == MIDI_TEST_SMF) smf_begin();
    m.start_us = time_us_64();
}

// Returns false when the test has ended by itself
static bool run_test(void) {
    switch (m.test) {
    case MIDI_TEST_ECHO:  run_echo(); return true;
    case MIDI_TEST_SWEEP: discard_input(); return run_sweep();
    case MIDI_TEST_SMF:   discard_input(); return run_smf();
    case MIDI_TEST_FLOOD: discard_input(); return run_flood();
    default:              return false;
    }
}

// Returns true once the cleanup and the end marker are queued. Output still
// in the queue is sent, even when the test was stopped, so that no message
// (a long SysEx in particular) is cut off.
static bool finish_test(void) {
    if (m.finish_step == 0) {
        if (m.test == MIDI_TEST_SMF && !smf_cleanup()) return false;
        m.packets = txq_w - m.pushed_base;
        m.finish_step = 1;
    }
    if (m.finish_step == 1) {
        if (m.test != MIDI_TEST_ECHO) {
            if (txq_space() < MARKER_MAX_PACKETS) return false;
            push_marker(test_names[m.test], "end");
        }
        m.finish_step = 2;
    }
    return true;
}

static void enter_default(void) {
    gen_midi_enable(true);
    m.phase = PH_DEFAULT;
}

void midi_task(void) {
    txq_drain();

    switch (m.phase) {
    case PH_DEFAULT:
        discard_input();
        forward_generator();
        if (m.req_test != MIDI_TEST_NONE) {
            gen_midi_enable(false);
            m.phase = PH_PREPARE;
        }
        break;

    case PH_PREPARE:
        // Echo input is held back (the host is throttled) until the test runs
        if (m.req_test != MIDI_TEST_ECHO) discard_input();
        forward_generator();
        if (m.req_test == MIDI_TEST_NONE)
            enter_default();
        else if (gen_midi_idle() && txq_space() >= MARKER_MAX_PACKETS)
            begin_test();
        break;

    case PH_RUN:
        if (m.req_seq != m.seq) {
            m.phase = PH_FINISH; // stopped or replaced
        } else if (!run_test()) {
            m.completed = true;
            m.phase = PH_FINISH;
        }
        break;

    case PH_FINISH:
        discard_input();
        if (finish_test()) {
            if (m.completed) {
                const uint64_t ms = (time_us_64() - m.start_us) / 1000;
                cmd_notify("midi %s done packets=%lu ms=%lu", test_names[m.test],
                           (unsigned long)m.packets, (unsigned long)ms);
                if (m.req_seq == m.seq) m.req_test = MIDI_TEST_NONE;
            }
            if (m.req_test == MIDI_TEST_NONE)
                enter_default();
            else
                m.phase = PH_PREPARE; // the generator is still off
        }
        break;
    }

    txq_drain();
}

//----------------------------------------------------------------------------
// API
//----------------------------------------------------------------------------

void midi_init(void) {
    m.phase = PH_DEFAULT;
    gen_midi_enable(true);
}

void midi_start_test(midi_test_t test, uint32_t param) {
    m.req_test = test;
    m.req_param = param;
    m.req_seq++;
}

void midi_set_default(void) {
    midi_start_test(MIDI_TEST_NONE, 0);
}

const char* midi_mode_name(void) {
    return test_names[m.req_test];
}
