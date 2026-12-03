#pragma once

void midi_init(void);
void midi_task(void);

// Returns MIDI to the default behaviour (random notes, discard input)
void midi_set_default(void);
