#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "audio.h"
#include "cmd.h"
#include "gen.h"
#include "hardware/watchdog.h"
#include "midi.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "stats.h"
#include "tusb.h"
#include "usb_descriptors.h"

extern const char* g_reset_reason;

#define LINE_MAX  128
#define MAX_ARGS  8
#define REPLY_MAX 768

static char line[LINE_MAX];
static size_t line_len;
static bool line_overflow;

static struct {
    bool pending;
    bool bootsel;
    absolute_time_t at;
} reboot;

static absolute_time_t last_command;

//----------------------------------------------------------------------------
// Output
//----------------------------------------------------------------------------

// Sends one line, or drops it whole when the host is not reading
static void send_line(const char* text, size_t len) {
    if (tud_cdc_write_available() < len + 1) {
        tud_cdc_write_flush();
        if (tud_cdc_write_available() < len + 1) {
            g_stats.cdc_tx_drops++;
            return;
        }
    }
    tud_cdc_write(text, (uint32_t)len);
    tud_cdc_write_char('\n');
    tud_cdc_write_flush();
}

static void vsend(const char* prefix, const char* fmt, va_list ap) {
    static char buf[REPLY_MAX];
    size_t len = (size_t)snprintf(buf, sizeof(buf), "%s", prefix);
    const int n = vsnprintf(buf + len, sizeof(buf) - len, fmt, ap);
    if (n > 0) len += (size_t)n;
    if (len >= sizeof(buf)) len = sizeof(buf) - 1;
    send_line(buf, len);
}

static void reply_ok(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void reply_ok(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsend("OK ", fmt, ap);
    va_end(ap);
}

static void reply_ok_empty(void) {
    send_line("OK", 2);
}

static void reply_err(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void reply_err(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsend("ERR ", fmt, ap);
    va_end(ap);
}

void cmd_notify(const char* fmt, ...) {
    if (!tud_cdc_connected()) return;
    va_list ap;
    va_start(ap, fmt);
    vsend("EVT ", fmt, ap);
    va_end(ap);
}

//----------------------------------------------------------------------------
// Reboot
//----------------------------------------------------------------------------

static void schedule_reboot(bool bootsel, uint32_t delay_ms) {
    reboot.pending = true;
    reboot.bootsel = bootsel;
    reboot.at = make_timeout_time_ms(delay_ms);
}

bool cmd_reboot_pending(void) {
    return reboot.pending;
}

static void do_reboot(void) {
    if (reboot.bootsel)
        reset_usb_boot(0, 0); // UF2 mass storage and PICOBOOT both enabled
    else
        watchdog_reboot(0, 0, 0);
    for (;;) tight_loop_contents();
}

// 1200 bps touch: the port is closed (DTR dropped) while set to 1200 baud
void tud_cdc_line_state_cb(uint8_t itf, bool dtr, bool rts) {
    (void)itf;
    (void)rts;
    if (dtr) {
        // A new session starts with an empty line buffer
        line_len = 0;
        line_overflow = false;
        return;
    }
    cdc_line_coding_t coding;
    tud_cdc_get_line_coding(&coding);
    if (coding.bit_rate == 1200) schedule_reboot(true, 20);
}

//----------------------------------------------------------------------------
// Commands
//----------------------------------------------------------------------------

typedef struct {
    const char* name;
    void (*handler)(int argc, char** argv);
} command_t;

static void cmd_help(int argc, char** argv);

static void cmd_version(int argc, char** argv) {
    reply_ok("version=%s serial=%s vid=%04x pid=%04x", FW_VERSION, usb_desc_serial(), USB_VID, USB_PID);
}

static void cmd_status(int argc, char** argv) {
    audio_status_t a;
    audio_get_status(&a);
    reply_ok("audio=default midi=default rate=%lu out_alt=%u out_bits=%u in_alt=%u in_bits=%u"
             " out_mute=%u out_vol=%d in_mute=%u in_vol=%d fb=0x%08lx host=%s reset=%s uptime_ms=%lu",
             (unsigned long)a.sample_rate, a.out_alt, a.out_bits, a.in_alt, a.in_bits,
             a.out_mute, a.out_volume, a.in_mute, a.in_volume, (unsigned long)a.feedback,
             usb_desc_host_os_name(), g_reset_reason, (unsigned long)to_ms_since_boot(get_absolute_time()));
}

static void cmd_stats(int argc, char** argv) {
    if (argc > 1) {
        if (strcmp(argv[1], "reset") != 0) {
            reply_err("unknown argument: %s", argv[1]);
            return;
        }
        memset(&g_stats, 0, sizeof(g_stats));
        reply_ok_empty();
        return;
    }
    char buf[REPLY_MAX];
    size_t len = 0;
#define STATS_PRINT(name) \
    len += (size_t)snprintf(buf + len, sizeof(buf) - len, "%s" #name "=%lu", len ? " " : "", (unsigned long)g_stats.name);
    STATS_FIELDS(STATS_PRINT)
#undef STATS_PRINT
    snprintf(buf + len, sizeof(buf) - len, " midi_gen_drops=%lu", (unsigned long)gen_midi_drops());
    reply_ok("%s", buf);
}

static void cmd_stop(int argc, char** argv) {
    audio_set_default();
    midi_set_default();
    reply_ok_empty();
}

static void cmd_reboot(int argc, char** argv) {
    bool bootsel = false;
    if (argc > 1) {
        if (strcmp(argv[1], "bootsel") != 0) {
            reply_err("unknown argument: %s", argv[1]);
            return;
        }
        bootsel = true;
    }
    reply_ok_empty();
    schedule_reboot(bootsel, 50);
}

static const command_t commands[] = {
    { "help",    cmd_help },
    { "version", cmd_version },
    { "status",  cmd_status },
    { "stats",   cmd_stats },
    { "stop",    cmd_stop },
    { "reboot",  cmd_reboot },
};

static void cmd_help(int argc, char** argv) {
    char buf[256];
    size_t len = 0;
    for (size_t i = 0; i < TU_ARRAY_SIZE(commands); i++)
        len += (size_t)snprintf(buf + len, sizeof(buf) - len, "%s%s", i ? " " : "", commands[i].name);
    reply_ok("%s", buf);
}

static void execute(char* text) {
    char* argv[MAX_ARGS];
    int argc = 0;
    for (char* tok = strtok(text, " \t"); tok && argc < MAX_ARGS; tok = strtok(NULL, " \t"))
        argv[argc++] = tok;
    if (argc == 0) return;

    g_stats.commands++;
    last_command = get_absolute_time();

    for (size_t i = 0; i < TU_ARRAY_SIZE(commands); i++) {
        if (strcmp(argv[0], commands[i].name) == 0) {
            commands[i].handler(argc, argv);
            return;
        }
    }
    reply_err("unknown command: %s", argv[0]);
}

//----------------------------------------------------------------------------
// Task
//----------------------------------------------------------------------------

void cmd_init(void) {
    line_len = 0;
    last_command = nil_time;
}

bool cmd_recent_activity(void) {
    return absolute_time_diff_us(last_command, get_absolute_time()) < 100000;
}

void cmd_task(void) {
    if (reboot.pending && time_reached(reboot.at)) do_reboot();

    while (tud_cdc_available()) {
        char buf[64];
        const uint32_t n = tud_cdc_read(buf, sizeof(buf));
        for (uint32_t i = 0; i < n; i++) {
            const char c = buf[i];
            if (c == '\n') {
                if (line_overflow) {
                    reply_err("line too long");
                } else {
                    line[line_len] = '\0';
                    execute(line);
                }
                line_len = 0;
                line_overflow = false;
            } else if (c == '\r') {
                // ignored, so that CRLF works too
            } else if (line_len < LINE_MAX - 1) {
                line[line_len++] = c;
            } else {
                line_overflow = true;
            }
        }
    }
}
