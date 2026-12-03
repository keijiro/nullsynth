#include "gen.h"
#include "midi.h"
#include "stats.h"
#include "tusb.h"

void midi_init(void) {
    gen_midi_enable(true);
}

void midi_set_default(void) {
    gen_midi_enable(true);
}

void midi_task(void) {
    uint8_t packet[4];

    // Received data is discarded in the default behaviour
    while (tud_midi_packet_read(packet)) g_stats.midi_rx_packets++;

    // Forward the generated pattern. When the host is not reading, the
    // TinyUSB FIFO fills up and the packets wait in the generator queue.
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
