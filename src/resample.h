#pragma once

#include <stdbool.h>
#include <stdint.h>

// Polyphase sample rate converter for 16-bit interleaved stereo, with a
// Kaiser-windowed sinc filter. It plays the default clip at the stream rate
// the clip was not made for (44.1 <-> 48 kHz). resample_init() runs once on
// core0; the rest belongs to core1.

#define RESAMPLE_TAPS 32  // filter length, in input samples

// Source of input frames (interleaved stereo)
typedef void (*resample_source_t)(int16_t* frames, uint32_t n);

// Builds the filter for in_rate -> out_rate. False if the ratio needs more
// phases than the table holds (it holds 44.1 <-> 48 kHz).
bool resample_init(uint32_t in_rate, uint32_t out_rate);
// Starts over: fills the filter with the source's first RESAMPLE_TAPS frames
void resample_start(resample_source_t source);
// Writes n output frames, left-justified Q31
void resample_run(int32_t (*out)[2], uint32_t n);
