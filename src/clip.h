#pragma once

#include <stdbool.h>
#include <stdint.h>

// The default clip (QOA, made by tools/make_clip.py and embedded at build
// time), decoded as an endless loop. clip_rewind() and clip_read() belong
// to core1; the rest is read-only after clip_init().

typedef struct {
    bool valid;         // false: the clip failed its checks and reads give silence
    uint32_t rate;      // Hz (0 when not valid)
    uint8_t channels;   // in the clip; reads are always stereo
    uint32_t length;    // frames in one pass
    uint32_t bytes;     // size of the QOA data
} clip_info_t;

// Checks the embedded clip and rewinds it. Called once, before core1 starts.
void clip_init(void);
void clip_get_info(clip_info_t* info);
// Goes back to the first frame of the clip
void clip_rewind(void);
// Reads n frames of interleaved stereo; the end of the clip runs into its start
void clip_read(int16_t* frames, uint32_t n);
