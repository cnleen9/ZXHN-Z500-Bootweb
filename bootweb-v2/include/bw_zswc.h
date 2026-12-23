/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_ZSWC_H
#define BW_ZSWC_H

#include <stdint.h>

#define BW_ZSWC_MAGIC       0x4357535au /* "ZSWC" little-endian */
#define BW_ZSWC_FORMAT_V2   2u
#define BW_ZSWC_HDR_SIZE    0x800u

struct bw_zswc_info {
    uint32_t format_ver;
    uint32_t payload_len;
    uint32_t payload_crc32;
    uint32_t header_len;
    uint32_t flags;
    char build_id[17];
    char board_id[17];
};

/* Validate a 2 KiB ZSWC header. max_payload is the slot payload capacity
 * (0xdf800). If require_v2 is non-zero, format_ver must be 2 and board_id
 * must be zx279128s-z500. */
int bw_zswc_validate(const uint8_t hdr[BW_ZSWC_HDR_SIZE],
                     uint32_t max_payload, int require_v2,
                     struct bw_zswc_info *out);
int bw_zswc_check_payload(const uint8_t hdr[BW_ZSWC_HDR_SIZE],
                          const uint8_t *payload, uint32_t payload_cap,
                          struct bw_zswc_info *out);

#endif