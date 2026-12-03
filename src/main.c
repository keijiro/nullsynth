#include "audio.h"
#include "cmd.h"
#include "gen.h"
#include "hardware/watchdog.h"
#include "led.h"
#include "midi.h"
#include "pico/stdlib.h"
#include "stats.h"
#include "tusb.h"
#include "usb_descriptors.h"
#include "usbctl.h"

#define WATCHDOG_TIMEOUT_MS   2000
#define CORE1_STALL_LIMIT_MS  500

const char* g_reset_reason = "power";
stats_t g_stats;

//----------------------------------------------------------------------------
// USB device callbacks
//----------------------------------------------------------------------------

void tud_mount_cb(void) {
    g_stats.usb_mounts++;
    usb_desc_lock_host_os(true);
    // A bus reset (after a soft disconnect, for example) does not call
    // tud_umount_cb, so the streaming state is reset here
    audio_on_mount();
}

void tud_umount_cb(void) {
    usb_desc_lock_host_os(false);
}

void tud_suspend_cb(bool remote_wakeup_en) {
    (void)remote_wakeup_en;
    g_stats.usb_suspends++;
}

void tud_resume_cb(void) {
}

//----------------------------------------------------------------------------
// Watchdog: fed only while both cores make progress
//----------------------------------------------------------------------------

static void watchdog_task(void) {
    static uint32_t last_beat;
    static absolute_time_t last_change;

    const uint32_t beat = gen_heartbeat();
    if (beat != last_beat) {
        last_beat = beat;
        last_change = get_absolute_time();
    }
    if (absolute_time_diff_us(last_change, get_absolute_time()) < CORE1_STALL_LIMIT_MS * 1000)
        watchdog_update();
}

//----------------------------------------------------------------------------
// Entry point
//----------------------------------------------------------------------------

int main(void) {
    if (watchdog_enable_caused_reboot())
        g_reset_reason = "watchdog";
    else if (watchdog_caused_reboot())
        g_reset_reason = "soft";

    led_init();
    usb_desc_init();
    gen_init();
    audio_init();
    midi_init();
    cmd_init();

    tud_init(BOARD_TUD_RHPORT);
    gen_launch();
    watchdog_enable(WATCHDOG_TIMEOUT_MS, true);

    for (;;) {
        tud_task();
        audio_task();
        midi_task();
        cmd_task();
        led_task();
        usbctl_task();
        watchdog_task();
    }
}
