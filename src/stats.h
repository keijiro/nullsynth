#pragma once

#include <stdint.h>

// Counters reported by the "stats" command. Updated on core0 only.
#define STATS_FIELDS(X) \
    X(out_packets)      /* audio host->device packets received */ \
    X(out_frames)       /* audio host->device sample frames received */ \
    X(out_empty)        /* zero-length host->device packets */ \
    X(out_misaligned)   /* packets whose size is not a whole number of frames */ \
    X(out_gaps)         /* USB frames skipped between host->device packets */ \
    X(in_packets)       /* audio device->host packets queued */ \
    X(in_frames)        /* audio device->host sample frames queued */ \
    X(in_underruns)     /* packets padded with silence (generator starved) */ \
    X(in_missed)        /* USB frames in which no device->host packet was queued */ \
    X(in_dropped)       /* device->host packets replaced by a zero-length packet (inject) */ \
    X(in_duplicated)    /* device->host packets sent twice (inject) */ \
    X(loop_overruns)    /* loopback: host->device packets that did not fit the ring */ \
    X(loop_underruns)   /* loopback: device->host packets padded with silence */ \
    X(latency_impulses) /* latency: impulses answered */ \
    X(midi_rx_packets)  /* USB-MIDI event packets received */ \
    X(midi_rx_sysex_drops) /* received SysEx messages that were not commands */ \
    X(midi_tx_packets)  /* USB-MIDI event packets sent */ \
    X(midi_tx_drops)    /* USB-MIDI event packets dropped (host not reading) */ \
    X(commands)         /* command lines processed (CDC and MIDI) */ \
    X(midi_commands)    /* commands received over MIDI SysEx */ \
    X(cdc_tx_drops)     /* CDC lines dropped (host not reading) */ \
    X(usb_mounts)       /* times the device was configured by the host */ \
    X(usb_suspends)     /* times the bus was suspended */ \
    X(alt_changes)      /* SET_INTERFACE requests on the streaming interfaces */ \
    X(rate_changes)     /* sample rate changes requested by the host */

#define STATS_DECLARE(name) uint32_t name;
typedef struct { STATS_FIELDS(STATS_DECLARE) } stats_t;
#undef STATS_DECLARE

extern stats_t g_stats;
