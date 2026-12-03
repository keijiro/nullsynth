#include "audio.h"
#include "cmd.h"
#include "hardware/pio.h"
#include "led.h"
#include "pico/stdlib.h"
#include "tusb.h"
#include "ws2812.pio.h"

#define LED_LEVEL 24 // the WS2812 is bright; keep it low

static PIO led_pio = pio0;
static uint led_sm;
static uint32_t last_grb = 0xffffffff;
static absolute_time_t next_update;

static void put_rgb(uint8_t r, uint8_t g, uint8_t b) {
    const uint32_t grb = ((uint32_t)g << 16) | ((uint32_t)r << 8) | b;
    if (grb == last_grb || pio_sm_is_tx_fifo_full(led_pio, led_sm)) return;
    pio_sm_put(led_pio, led_sm, grb << 8);
    last_grb = grb;
}

void led_init(void) {
    gpio_init(PICO_DEFAULT_WS2812_POWER_PIN);
    gpio_set_dir(PICO_DEFAULT_WS2812_POWER_PIN, GPIO_OUT);
    gpio_put(PICO_DEFAULT_WS2812_POWER_PIN, 1);

    led_sm = pio_claim_unused_sm(led_pio, true);
    const uint offset = pio_add_program(led_pio, &ws2812_program);
    ws2812_program_init(led_pio, led_sm, offset, PICO_DEFAULT_WS2812_PIN, 800000);
    put_rgb(LED_LEVEL, 0, 0);
}

void led_task(void) {
    if (!time_reached(next_update)) return;
    next_update = make_timeout_time_ms(20);

    if (cmd_reboot_pending() || cmd_recent_activity())
        put_rgb(LED_LEVEL, LED_LEVEL, LED_LEVEL);
    else if (tud_suspended())
        put_rgb(0, 0, 0);
    else if (!tud_mounted())
        put_rgb(LED_LEVEL, 0, 0);
    else if (audio_is_streaming())
        put_rgb(0, 0, LED_LEVEL);
    else
        put_rgb(0, LED_LEVEL, 0);
}
