/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_NAND_H
#define BW_NAND_H

#include <stddef.h>
#include <stdint.h>

/* Raw zx-qspi + W25N01GV driver. Offsets are byte offsets in the 128 MiB
 * logical address space (no OOB), matching Linux'/U-Boot's view. */

int bw_nand_init(void);
int bw_nand_read_id(uint8_t id[3]);

int bw_nand_read(uint32_t offset, void *dst, size_t len);
int bw_nand_read_oob(uint32_t block_offset, uint8_t *dst, size_t len);
int bw_nand_is_bad(uint32_t block_offset, int *bad);

int bw_nand_erase_block(uint32_t block_offset);
int bw_nand_write_page(uint32_t page_offset, const uint8_t *page);
int bw_nand_write(uint32_t offset, const void *src, size_t len);

int bw_nand_read_crc(uint32_t offset, uint32_t len, uint32_t *crc_out);

#endif