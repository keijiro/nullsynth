#include "audio.h"
#include "cmd.h"
#include "led.h"
#include "pico/stdlib.h"
#include "tusb.h"

// LED type: NULLSYNTH_LED_{AUTO,WS2812,GPIO,NONE} comes from CMake.
// Auto picks the board's WS2812, then its plain LED, then nothing.
#define LED_NONE   0
#define LED_WS2812 1
#define LED_GPIO   2

#if defined(NULLSYNTH_LED_WS2812)
    #ifndef PICO_DEFAULT_WS2812_PIN
        #error "NULLSYNTH_LED=ws2812 needs PICO_DEFAULT_WS2812_PIN in the board definition"
    #endif
    #define LED_TYPE LED_WS2812
#elif defined(NULLSYNTH_LED_GPIO)
    #ifndef PICO_DEFAULT_LED_PIN
        #error "NULLSYNTH_LED=gpio needs PICO_DEFAULT_LED_PIN in the board definition"
    #endif
    #define LED_TYPE LED_GPIO
#elif defined(NULLSYNTH_LED_NONE)
    #define LED_TYPE LED_NONE
#elif defined(PICO_DEFAULT_WS2812_PIN)
    #define LED_TYPE LED_WS2812
#elif defined(PICO_DEFAULT_LED_PIN)
    #define LED_TYPE LED_GPIO
#else
    #define LED_TYPE LED_NONE
#endif

typedef enum {
    STATE_UNCONFIGURED,
    STATE_IDLE,
    STATE_STREAMING,
    STATE_ACTIVITY, // command received or reboot pending
    STATE_SUSPENDED,
} led_state_t;

static absolute_time_t next_update;

static led_state_t current_state(void) {
    if (cmd_reboot_pending() || cmd_recent_activity()) return STATE_ACTIVITY;
    if (tud_suspended()) return STATE_SUSPENDED;
    if (!tud_mounted()) return STATE_UNCONFIGURED;
    if (audio_is_streaming()) return STATE_STREAMING;
    return STATE_IDLE;
}

#if LED_TYPE == LED_WS2812

#include "hardware/pio.h"
#include "ws2812.pio.h"

#define LED_LEVEL 24 // the WS2812 is bright; keep it low

static PIO led_pio = pio0;
static uint led_sm;
static uint32_t last_grb = 0xffffffff;

static void put_rgb(uint8_t r, uint8_t g, uint8_t b) {
    const uint32_t grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | b;
    if (grb == last_grb || pio_sm_is_tx_fifo_full(led_pio, led_sm)) return;
    pio_sm_put(led_pio, led_sm, grb << 8);
    last_grb = grb;
}

void led_init(void) {
#ifdef PICO_DEFAULT_WS2812_POWER_PIN
    gpio_init(PICO_DEFAULT_WS2812_POWER_PIN);
    gpio_set_dir(PICO_DEFAULT_WS2812_POWER_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_WS2812_POWER_PIN, 1);
#endif
    led_sm = pio_claim_unused_sm(led_pio, true);
    const uint offset = pio_add_program(led_pio, &ws2812_program);
    ws2812_program_init(led_pio, led_sm, offset, PICO_DEFAULT_WS2812_PIN, 800000);
    put_rgb(LED_LEVEL, 0, 0);
}

void led_task(void) {
    if (!time_reached(next_update)) return;
    next_update = make_timeout_time_ms(20);

    switch (current_state()) {
    case STATE_ACTIVITY:     put_rgb(LED_LEVEL, LED_LEVEL, LED_LEVEL); break;
    case STATE_SUSPENDED:    put_rgb(0, 0, 0); break;
    case STATE_UNCONFIGURED: put_rgb(LED_LEVEL, 0, 0); break;
    case STATE_STREAMING:    put_rgb(0, 0, LED_LEVEL); break;
    case STATE_IDLE:         put_rgb(0, LED_LEVEL, 0); break;
    }
}

#elif LED_TYPE == LED_GPIO

#ifdef PICO_DEFAULT_LED_PIN_INVERTED
    #define LED_ON_LEVEL (!PICO_DEFAULT_LED_PIN_INVERTED)
#else
    #define LED_ON_LEVEL 1
#endif

static void put_led(bool on) {
    gpio_put(PICO_DEFAULT_LED_PIN, on ? LED_ON_LEVEL : !LED_ON_LEVEL);
}

void led_init(void) {
    gpio_init(PICO_DEFAULT_LED_PIN);
    gpio_set_dir(PICO_DEFAULT_LED_PIN, GPIO_OUT);
    put_led(false);
}

// A single-colour LED shows the state as a pattern:
// slow blink = not configured, on = idle, fast blink = streaming,
// off = suspended or command received (brief) / reboot pending
void led_task(void) {
    if (!time_reached(next_update)) return;
    next_update = make_timeout_time_ms(20);

    const uint32_t ms = to_ms_since_boot(get_absolute_time());
    switch (current_state()) {
    case STATE_ACTIVITY:
    case STATE_SUSPENDED:    put_led(false); break;
    case STATE_UNCONFIGURED: put_led((ms / 500) & 1); break;
    case STATE_STREAMING:    put_led((ms / 100) & 1); break;
    case STATE_IDLE:         put_led(true); break;
    }
}

#else

void led_init(void) {}
void led_task(void) { (void)current_state; (void)next_update; }

#endif
