#pragma once

#include <stdbool.h>

void cmd_init(void);
void cmd_task(void);

// Asynchronous notification: sends "EVT <text>" as one line
void cmd_notify(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

// True while a reboot has been requested but not carried out yet
bool cmd_reboot_pending(void);
// True for a short while after a command line was received
bool cmd_recent_activity(void);
