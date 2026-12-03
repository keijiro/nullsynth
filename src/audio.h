#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t sample_rate;
    uint8_t out_alt, in_alt;    // 0 = idle
    uint8_t out_bits, in_bits;  // 0 when idle
    bool out_mute, in_mute;
    int16_t out_volume, in_volume; // 1/256 dB
    uint32_t feedback;          // 16.16 samples per frame
} audio_status_t;

void audio_init(void);
void audio_task(void);
void audio_get_status(audio_status_t* st);
bool audio_is_streaming(void);

// Returns the stream to the default behaviour (sine sweep, discard input)
void audio_set_default(void);
