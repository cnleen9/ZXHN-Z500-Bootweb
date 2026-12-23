/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_CRC32_H
#define BW_CRC32_H

#include <stddef.h>
#include <stdint.h>

/* Standard Ethernet/zlib CRC32 (reflected polynomial 0xEDB88320). */
uint32_t bw_crc32_update(uint32_t crc, const void *data, size_t len);
uint32_t bw_crc32(const void *data, size_t len);

#endif