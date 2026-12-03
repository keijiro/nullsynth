#pragma once

// Status display on the board's LED. The type (WS2812, plain GPIO LED or
// none) follows the board definition unless NULLSYNTH_LED overrides it.
//
//   state                          WS2812   single-colour LED
//   not configured by a host       red      slow blink
//   configured, idle               green    on
//   audio streaming                blue     fast blink
//   command received / reboot      white    off (brief) / off
//   bus suspended                  off      off
void led_init(void);
void led_task(void);
