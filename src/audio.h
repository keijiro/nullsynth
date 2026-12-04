#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef enum {
    AUDIO_MODE_DEFAULT = 0, // default clip on the input, output discarded
    AUDIO_MODE_LOOPBACK,    // output samples sent back on the input
    AUDIO_MODE_LATENCY,     // an impulse on the output is answered on the input
    AUDIO_MODE_TONES,       // a different sine on each input channel
} audio_mode_t;

typedef enum {
    AUDIO_INJECT_OFF = 0,
    AUDIO_INJECT_DROP,      // a zero-length input packet; its samples are lost
    AUDIO_INJECT_DUP,       // the previous input packet is sent again
} audio_inject_t;

typedef struct {
    const char* mode;
    int32_t drift_ppm;
    audio_inject_t inject;
    uint32_t inject_every;
    uint32_t sample_rate;
    uint8_t out_alt, in_alt;    // 0 = idle
    uint8_t out_bits, in_bits;  // 0 when idle
    bool out_mute, in_mute;
    int16_t out_volume, in_volume; // 1/256 dB
    uint32_t feedback;          // 16.16 samples per frame
} audio_status_t;

void audio_init(void);
// The host configured the device: every streaming interface is at alt 0
void audio_on_mount(void);
void audio_task(void);
void audio_get_status(audio_status_t* st);
bool audio_is_streaming(void);

// Signal mode. The tone frequencies apply to AUDIO_MODE_TONES.
void audio_set_mode(audio_mode_t mode);
void audio_set_tones(uint32_t left_hz, uint32_t right_hz);
// Offsets the device clock (feedback value and input rate) by ppm
void audio_set_drift(int32_t ppm);
// Injects a glitch into every n-th input packet
void audio_set_inject(audio_inject_t type, uint32_t every);

// Returns everything to the default behaviour: default clip, discard output,
// no drift, no injection
void audio_set_default(void);
