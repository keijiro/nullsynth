#pragma once

#include <stdbool.h>
#include <stdint.h>

// Self-timed soft disconnect and re-enumeration. The device removes its D+
// pull-up, waits, optionally switches the descriptor profile, and connects
// again. The CDC port disappears meanwhile, so everything runs on timers.

void usbctl_task(void);

// Disconnects for off_ms, then reconnects with the same profile
void usbctl_disconnect(uint32_t off_ms);

// Re-enumerates with the given profile. With revert_s > 0 the device goes
// back to profile 0 after that many seconds, in case the host never brings
// the new identity up (macOS accessory approval, for example).
void usbctl_set_profile(uint8_t profile, uint32_t revert_s);

// True from the command until the device has connected again
bool usbctl_busy(void);
