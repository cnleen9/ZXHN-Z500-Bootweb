/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_FLASH_H
#define BW_FLASH_H

#include <stddef.h>
#include <stdint.h>

/* Whitelisted flash write/erase helpers. All offsets are logical NAND byte
 * offsets (no OOB). Writes are compiled out when BW_WRITE_DISABLED is set. */

int bw_flash_write_region(const char *name, const void *src, uint32_t len);
int bw_flash_write_region_offset(const char *name, uint32_t rel_off,
                                 const void *src, uint32_t len);
int bw_flash_erase_region(const char *name);
int bw_flash_verify(uint32_t offset, const void *src, uint32_t len);
/* Self-upgrade the slot C image (ZSWC v2 header + payload) with the first
 * NAND block erased/programmed last, and page 0 (the 2 KiB header) written
 * only after payload pages 1..N are verified. Never touches BWMETA. */
int bw_flash_write_slotc_image(const uint8_t *img, uint32_t len);

/* Validate a 512-byte vendor header blob against kernel at kernel_off.
 * Returns 0 on success, negative on structural or kernel CRC mismatch. */
int bw_flash_validate_vhdr_blob(const uint8_t vhdr[512], uint32_t kernel_off,
                                int check_kernel_crc);
/* Read header at vhdr_off and validate against kernel_off. */
int bw_flash_validate_slot_header(uint32_t vhdr_off, uint32_t kernel_off,
                                  int check_kernel_crc);
int bw_flash_header_present(uint32_t vhdr_off);
int bw_flash_region_crc(uint32_t offset, uint32_t len, uint32_t *crc_out);

#endif