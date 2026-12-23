/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_ETH_H
#define BW_ETH_H

#include <stdint.h>

typedef void (*bw_eth_rx_fn)(const uint8_t *frame, uint16_t len);
void bw_eth_set_rx_cb(bw_eth_rx_fn fn);
int bw_eth_init(const uint8_t mac[6]);
void bw_eth_poll(void);
int bw_eth_send(const void *frame, uint16_t len);
void bw_eth_stats(void);
void bw_eth_debug(void);
int bw_eth_link_up_mask(void);

int bw_mdio_init(void);
int bw_mdio_read(int phy, int reg);
int bw_mdio_write(int phy, int reg, uint16_t val);
int bw_phy_bringup(int phy);

#endif