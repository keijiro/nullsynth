#include "pico/stdlib.h"
#include "tusb.h"
#include "usb_descriptors.h"
#include "usbctl.h"

#define REPLY_GRACE_MS    50   // lets the command's reply go out first
#define PROFILE_OFF_MS    500  // disconnected time for a profile change

static struct {
    enum { UC_IDLE, UC_WAIT_REPLY, UC_OFF } phase;
    absolute_time_t at;
    uint32_t off_ms;
    int next_profile;          // -1: keep the current one
    bool revert_pending;
    absolute_time_t revert_at;
} uc = { .next_profile = -1 };

static void schedule(uint32_t off_ms, int profile) {
    uc.phase = UC_WAIT_REPLY;
    uc.at = make_timeout_time_ms(REPLY_GRACE_MS);
    uc.off_ms = off_ms;
    uc.next_profile = profile;
}

void usbctl_disconnect(uint32_t off_ms) {
    schedule(off_ms, -1);
}

void usbctl_set_profile(uint8_t profile, uint32_t revert_s) {
    schedule(PROFILE_OFF_MS, profile);
    uc.revert_pending = revert_s > 0 && profile != 0;
    if (uc.revert_pending) uc.revert_at = make_timeout_time_ms(REPLY_GRACE_MS + PROFILE_OFF_MS + revert_s * 1000);
}

bool usbctl_busy(void) {
    return uc.phase != UC_IDLE;
}

void usbctl_task(void) {
    switch (uc.phase) {
    case UC_IDLE:
        if (uc.revert_pending && time_reached(uc.revert_at)) {
            uc.revert_pending = false;
            schedule(PROFILE_OFF_MS, 0);
        }
        break;
    case UC_WAIT_REPLY:
        if (time_reached(uc.at)) {
            tud_disconnect();
            if (uc.next_profile >= 0) usb_desc_set_profile((uint8_t)uc.next_profile);
            uc.at = make_timeout_time_ms(uc.off_ms);
            uc.phase = UC_OFF;
        }
        break;
    case UC_OFF:
        if (time_reached(uc.at)) {
            tud_connect();
            uc.phase = UC_IDLE;
        }
        break;
    }
}
