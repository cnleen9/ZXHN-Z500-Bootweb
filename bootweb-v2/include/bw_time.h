/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_TIME_H
#define BW_TIME_H

#include <stdint.h>

void bw_gt_init(void);
uint64_t bw_gt_counter(void);
uint64_t bw_time_ms(void);
void bw_delay_us(uint32_t us);
uint32_t bw_rand32(void);

#endif