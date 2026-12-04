#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "audio.h"
#include "clip.h"
#include "cmd.h"
#include "gen.h"
#include "hardware/watchdog.h"
#include "midi.h"
#include "pico/bootrom.h"
#include "pico/stdlib.h"
#include "stats.h"
#include "tusb.h"
#include "usb_descriptors.h"
#include "usbctl.h"

extern const char* g_reset_reason;

#define LINE_MAX  CMD_LINE_MAX
#define MAX_ARGS  8
#define REPLY_MAX 768

#define NO_CABLE  -1
#define REPLY_WAIT_MAX_MS 300 // longest wait for MIDI replies before a reboot

static char line[LINE_MAX];
static size_t line_len;
static bool line_overflow;

static struct {
    bool pending;
    bool bootsel;
    absolute_time_t at;
    absolute_time_t limit;
} reboot;

static absolute_time_t last_command;

// Where the reply to the command being executed goes: the MIDI cable it came
// in on, or NO_CABLE for CDC
static int reply_cable = NO_CABLE;
// Cable of the last command received over MIDI; EVT lines go there as well
static int notify_cable = NO_CABLE;

//----------------------------------------------------------------------------
// Output
//----------------------------------------------------------------------------

// Sends one line on CDC, or drops it whole when the host is not reading
static void send_cdc(const char* text, size_t len) {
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

// Sends a reply to wherever the current command came from
static void send_line(const char* text, size_t len) {
    if (reply_cable == NO_CABLE)
        send_cdc(text, len);
    else
        midi_send_text((uint8_t)reply_cable, text, len);
}

static char line_buf[REPLY_MAX];

static size_t format_line(const char* prefix, const char* fmt, va_list ap) {
    size_t len = (size_t)snprintf(line_buf, sizeof(line_buf), "%s", prefix);
    const int n = vsnprintf(line_buf + len, sizeof(line_buf) - len, fmt, ap);
    if (n > 0) len += (size_t)n;
    if (len >= sizeof(line_buf)) len = sizeof(line_buf) - 1;
    return len;
}

static void vsend(const char* prefix, const char* fmt, va_list ap) {
    send_line(line_buf, format_line(prefix, fmt, ap));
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
    const bool cdc = tud_cdc_connected();
    if (!cdc && notify_cable == NO_CABLE) return;
    va_list ap;
    va_start(ap, fmt);
    const size_t len = format_line("EVT ", fmt, ap);
    va_end(ap);
    if (cdc) send_cdc(line_buf, len);
    if (notify_cable != NO_CABLE) midi_send_text((uint8_t)notify_cable, line_buf, len);
}

//----------------------------------------------------------------------------
// Reboot
//----------------------------------------------------------------------------

static void schedule_reboot(bool bootsel, uint32_t delay_ms) {
    reboot.pending = true;
    reboot.bootsel = bootsel;
    reboot.at = make_timeout_time_ms(delay_ms);
    reboot.limit = make_timeout_time_ms(delay_ms + REPLY_WAIT_MAX_MS);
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
    reply_ok("version=%s serial=%s vid=%04x pid=%04x", FW_VERSION, usb_desc_serial(), USB_VID, usb_desc_pid());
}

static void cmd_status(int argc, char** argv) {
    audio_status_t a;
    audio_get_status(&a);
    static const char* const inject_names[] = { "off", "drop", "dup" };
    char inject[24];
    if (a.inject == AUDIO_INJECT_OFF)
        snprintf(inject, sizeof(inject), "off");
    else
        snprintf(inject, sizeof(inject), "%s/%lu", inject_names[a.inject], (unsigned long)a.inject_every);
    clip_info_t clip;
    clip_get_info(&clip);
    reply_ok("audio=%s clip=%s drift=%ld inject=%s midi=%s profile=%u rate=%lu out_alt=%u out_bits=%u in_alt=%u in_bits=%u"
             " out_mute=%u out_vol=%d in_mute=%u in_vol=%d fb=0x%08lx host=%s reset=%s uptime_ms=%lu",
             a.mode, clip.valid ? "ok" : "invalid", (long)a.drift_ppm, inject,
             midi_mode_name(), usb_desc_profile(), (unsigned long)a.sample_rate, a.out_alt, a.out_bits, a.in_alt, a.in_bits,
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

// Parses a decimal argument in [lo, hi]. Replies with an error if it fails.
static bool parse_arg(const char* text, uint32_t lo, uint32_t hi, uint32_t* value) {
    char* end;
    const unsigned long v = strtoul(text, &end, 10);
    if (*text == '\0' || *end != '\0' || *text == '-' || v < lo || v > hi) {
        reply_err("bad argument: %s (%lu-%lu)", text, (unsigned long)lo, (unsigned long)hi);
        return false;
    }
    *value = (uint32_t)v;
    return true;
}

#define MIDI_USAGE "usage: midi echo | sweep [interval_us] | smf | flood [count]"
#define MIDI_SWEEP_INTERVAL_DEFAULT 1000
#define MIDI_FLOOD_COUNT_DEFAULT    100000

static void cmd_midi(int argc, char** argv) {
    if (argc < 2) {
        reply_err(MIDI_USAGE);
        return;
    }
    const char* test = argv[1];
    uint32_t param = 0;
    midi_test_t id;
    int max_args = 2;
    if (strcmp(test, "echo") == 0) {
        id = MIDI_TEST_ECHO;
    } else if (strcmp(test, "sweep") == 0) {
        id = MIDI_TEST_SWEEP;
        param = MIDI_SWEEP_INTERVAL_DEFAULT;
        max_args = 3;
        if (argc > 2 && !parse_arg(argv[2], 0, 1000000, &param)) return;
    } else if (strcmp(test, "smf") == 0) {
        id = MIDI_TEST_SMF;
    } else if (strcmp(test, "flood") == 0) {
        id = MIDI_TEST_FLOOD;
        param = MIDI_FLOOD_COUNT_DEFAULT;
        max_args = 3;
        if (argc > 2 && !parse_arg(argv[2], 1, 100000000, &param)) return;
    } else {
        reply_err(MIDI_USAGE);
        return;
    }
    if (argc > max_args) {
        reply_err(MIDI_USAGE);
        return;
    }
    midi_start_test(id, param);
    reply_ok_empty();
}

#define AUDIO_USAGE "usage: audio loopback | latency | tones [left_hz right_hz] | drift <ppm> | inject <drop|dup|off> [every]"
#define AUDIO_TONE_LEFT_DEFAULT   1000
#define AUDIO_TONE_RIGHT_DEFAULT  1500
#define AUDIO_INJECT_EVERY_DEFAULT 1000
#define AUDIO_DRIFT_MAX           1000

static void cmd_audio(int argc, char** argv) {
    const char* what = argc > 1 ? argv[1] : "";
    if (strcmp(what, "loopback") == 0 && argc == 2) {
        audio_set_mode(AUDIO_MODE_LOOPBACK);
    } else if (strcmp(what, "latency") == 0 && argc == 2) {
        audio_set_mode(AUDIO_MODE_LATENCY);
    } else if (strcmp(what, "tones") == 0 && (argc == 2 || argc == 4)) {
        uint32_t left = AUDIO_TONE_LEFT_DEFAULT, right = AUDIO_TONE_RIGHT_DEFAULT;
        if (argc == 4 && (!parse_arg(argv[2], 1, 20000, &left) || !parse_arg(argv[3], 1, 20000, &right))) return;
        audio_set_tones(left, right);
        audio_set_mode(AUDIO_MODE_TONES);
    } else if (strcmp(what, "drift") == 0 && argc == 3) {
        // Signed: parse the magnitude and apply the sign
        const bool negative = argv[2][0] == '-';
        uint32_t ppm;
        if (!parse_arg(argv[2] + (negative || argv[2][0] == '+'), 0, AUDIO_DRIFT_MAX, &ppm)) return;
        audio_set_drift(negative ? -(int32_t)ppm : (int32_t)ppm);
    } else if (strcmp(what, "inject") == 0 && (argc == 3 || argc == 4)) {
        audio_inject_t type;
        if (strcmp(argv[2], "drop") == 0) type = AUDIO_INJECT_DROP;
        else if (strcmp(argv[2], "dup") == 0) type = AUDIO_INJECT_DUP;
        else if (strcmp(argv[2], "off") == 0 && argc == 3) type = AUDIO_INJECT_OFF;
        else { reply_err(AUDIO_USAGE); return; }
        uint32_t every = AUDIO_INJECT_EVERY_DEFAULT;
        if (argc == 4 && !parse_arg(argv[3], 1, 1000000, &every)) return;
        audio_set_inject(type, type == AUDIO_INJECT_OFF ? 0 : every);
    } else {
        reply_err(AUDIO_USAGE);
        return;
    }
    reply_ok_empty();
}

#define USB_USAGE "usage: usb disconnect [ms] | profile [n [revert_s]]"

static void cmd_usb(int argc, char** argv) {
    const char* what = argc > 1 ? argv[1] : "";
    if (strcmp(what, "profile") == 0 && argc == 2) {
        reply_ok("profile=%u pid=%04x midi_ports=%u", usb_desc_profile(), usb_desc_pid(), usb_desc_midi_ports());
        return;
    }
    if (usbctl_busy()) {
        reply_err("busy");
        return;
    }
    if (strcmp(what, "disconnect") == 0 && argc <= 3) {
        uint32_t ms = 1000;
        if (argc == 3 && !parse_arg(argv[2], 10, 60000, &ms)) return;
        reply_ok_empty();
        usbctl_disconnect(ms);
    } else if (strcmp(what, "profile") == 0 && argc <= 4) {
        uint32_t profile, revert = 0;
        if (!parse_arg(argv[2], 0, USB_PROFILE_COUNT - 1, &profile)) return;
        if (argc == 4 && !parse_arg(argv[3], 1, 3600, &revert)) return;
        reply_ok_empty();
        usbctl_set_profile((uint8_t)profile, revert);
    } else {
        reply_err(USB_USAGE);
    }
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
    { "audio",   cmd_audio },
    { "midi",    cmd_midi },
    { "usb",     cmd_usb },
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

void cmd_execute_midi(const char* text, size_t len, uint8_t cable) {
    g_stats.midi_commands++;
    notify_cable = cable;
    reply_cable = cable;

    bool blank = true, bad = false;
    for (size_t i = 0; i < len && i < LINE_MAX - 1; i++) {
        if (text[i] < 0x20 || text[i] > 0x7e) bad = true;
        else if (text[i] != ' ') blank = false;
    }
    if (len >= LINE_MAX) {
        reply_err("line too long");
    } else if (bad) {
        reply_err("bad character");
    } else if (blank) {
        reply_err("empty command");
    } else {
        char buf[LINE_MAX];
        memcpy(buf, text, len);
        buf[len] = '\0';
        execute(buf);
    }

    reply_cable = NO_CABLE;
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
    if (reboot.pending && time_reached(reboot.at)) {
        // A reply sent over MIDI goes out first, unless the output is stuck
        if (midi_replies_pending() && !time_reached(reboot.limit))
            reboot.at = make_timeout_time_ms(20);
        else
            do_reboot();
    }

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
