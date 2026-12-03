#pragma once

// Status display on the on-board WS2812:
//   red      not configured by a host
//   green    configured, idle
//   blue     audio streaming in either direction
//   white    command received (brief flash) or reboot pending
//   off      bus suspended
void led_init(void);
void led_task(void);
