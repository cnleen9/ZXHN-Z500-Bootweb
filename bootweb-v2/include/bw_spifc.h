/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_SPIFC_H
#define BW_SPIFC_H

#include <stdint.h>

int bw_spifc_init(void);
uint32_t bw_spifc_read_reg(uint32_t off);
int bw_spifc_op(uint8_t opcode, uint32_t addr, uint8_t addr_len,
                uint8_t dummy, int dir, uint8_t *in, const uint8_t *out,
                uint32_t len, int quad);

#endif