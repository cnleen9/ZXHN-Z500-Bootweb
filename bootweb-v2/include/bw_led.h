/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_LED_H
#define BW_LED_H

void bw_led_init(void);
void bw_led_blink_start(void);
void bw_led_boot_ok(void);
void bw_led_poll(void);

#endif