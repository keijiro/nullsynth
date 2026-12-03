#pragma once

#include <stdbool.h>
#include <stdint.h>

// Signal and MIDI pattern generator running on core1.
// Audio frames are interleaved stereo, signed Q31 (left-justified) samples.

typedef enum {
    GEN_AUDIO_SILENCE = 0,
    GEN_AUDIO_SWEEP,
} gen_audio_signal_t;

// Called on core0 before gen_launch()
void gen_init(void);
void gen_launch(void);

// Incremented continuously by core1; used as a liveness check
uint32_t gen_heartbeat(void);

// Core0 side of the audio ring. A configuration change flushes the samples
// generated with the previous settings.
void gen_audio_configure(uint32_t sample_rate, gen_audio_signal_t signal);
// Pops up to n frames. Returns the number of frames popped. *pending is set
// (and nothing is popped) while core1 has not yet applied the latest
// configuration, and while the ring refills after it did.
uint32_t gen_audio_pop(int32_t* frames, uint32_t n, bool* pending);

// Default MIDI pattern (random notes and CCs) on or off. Turning it off
// releases every sounding note first.
void gen_midi_enable(bool enable);
// Core0 side of the MIDI queue (USB-MIDI event packets)
bool gen_midi_peek(uint8_t packet[4]);
void gen_midi_pop(void);
// Packets core1 could not queue because the queue was full
uint32_t gen_midi_drops(void);
