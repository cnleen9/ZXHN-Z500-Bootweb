/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_NET_H
#define BW_NET_H

#include <stdint.h>

int bw_net_init(const uint8_t mac[6]);
void bw_net_poll(void);
void bw_net_print_ip(void);
int bw_net_ready(void);

#endif