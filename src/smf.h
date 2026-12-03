#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Standard MIDI File reader (format 0 and 1). The tracks of a format 1 file
// are merged in time order; at equal ticks the lower track comes first, so the
// conductor track's tempo changes precede the notes.

#define SMF_MAX_TRACKS 16

typedef enum {
    SMF_EV_MIDI,   // channel or system common message in msg[0..len)
    SMF_EV_SYSEX,  // SysEx: F0 (if sysex_f0) followed by data[0..len)
    SMF_EV_TEMPO,  // tempo in microseconds per quarter note
    SMF_EV_END,    // every track ended; tick = the longest track's end
} smf_event_kind_t;

typedef struct {
    smf_event_kind_t kind;
    uint32_t tick;
    uint32_t len;
    uint8_t msg[3];
    const uint8_t* data;
    bool sysex_f0;  // false for an F7 escape event, sent as is
    uint32_t tempo;
} smf_event_t;

typedef struct {
    const uint8_t* pos;
    const uint8_t* end;
    uint32_t tick;      // tick of the event at pos
    uint8_t running;    // running status, 0 if none
    bool done;
} smf_track_t;

typedef struct {
    uint16_t division;  // ticks per quarter note
    uint8_t n_tracks;
    uint32_t end_tick;
    smf_track_t tracks[SMF_MAX_TRACKS];
} smf_t;

// Returns false if the data is not a supported SMF (format 2, SMPTE
// division, too many tracks or a truncated header)
bool smf_open(smf_t* smf, const uint8_t* data, size_t size);

// Reads the next event in time order. Returns SMF_EV_END forever once
// every track has ended. Truncated or malformed tracks end early.
void smf_next(smf_t* smf, smf_event_t* ev);
