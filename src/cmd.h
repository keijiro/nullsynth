#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Longest command line, terminator included: 127 characters
#define CMD_LINE_MAX 128

void cmd_init(void);
void cmd_task(void);

// Runs a command received over MIDI (F0 7D "NullSynth cmd " <text> F7) and
// sends the reply back on the same cable. len is the full length of the
// text; when it is CMD_LINE_MAX or more, only the first CMD_LINE_MAX - 1
// characters are in text and the command is rejected as too long.
void cmd_execute_midi(const char* text, size_t len, uint8_t cable);

// Asynchronous notification: sends "EVT <text>" as one line on CDC, and
// over MIDI too once a command has come in over MIDI
void cmd_notify(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// True while a reboot has been requested but not carried out yet
bool cmd_reboot_pending(void);
// True for a short while after a command line was received
bool cmd_recent_activity(void);
