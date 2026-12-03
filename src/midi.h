#pragma once

#include <stdint.h>

typedef enum {
    MIDI_TEST_NONE = 0, // default behaviour: random notes, discard input
    MIDI_TEST_ECHO,     // send every received packet back
    MIDI_TEST_SWEEP,    // CC, pitch bend and aftertouch sweeps on all channels
    MIDI_TEST_SMF,      // embedded SMF with MIDI clock
    MIDI_TEST_FLOOD,    // counter-carrying messages at maximum throughput
} midi_test_t;

void midi_init(void);
void midi_task(void);

// Starts a test, replacing any test that is running. param: the sweep's
// interval in microseconds (0 = unpaced), the flood's packet count.
void midi_start_test(midi_test_t test, uint32_t param);

// Returns MIDI to the default behaviour (random notes, discard input)
void midi_set_default(void);

// Name of the requested mode: "default", "echo", "sweep", "smf" or "flood"
const char* midi_mode_name(void);
