/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_BACKUP_H
#define BW_BACKUP_H

#include <stddef.h>
#include <stdint.h>

/* .bwbak footer layout (little-endian, 8192 bytes):
 *   0x0000 magic[8] = "BWBAK1\0\0"
 *   0x0008 version u32 = 1
 *   0x000c flash_size u32 (128 MiB)
 *   0x0010 block_size u32 (128 KiB)
 *   0x0014 block_count u32 (1024)
 *   0x0018 created_at u32
 *   0x001c region_count u32
 *   0x0020 part_tbl_off u32 = 0x40
 *   0x0024 block_crc_off u32 = 0x400
 *   0x0028 footer_size u32 = 0x2000
 *   0x0040 partition table, 32 bytes/entry:
 *          name[16], offset u32, size u32, flags u32, write_class u32
 *   0x0400 block_crc[1024] u32
 *   0x1400 footer_crc32 u32 (computed over 8192 bytes with this field zero)
 */
#define BWBAK_FOOTER_SIZE       0x2000u
#define BWBAK_PART_TBL_OFF      0x0040u
#define BWBAK_PART_ENTRY_SIZE   32u
#define BWBAK_BLOCK_CRC_OFF     0x0400u
#define BWBAK_FOOTER_CRC_OFF    0x1400u
#define BWBAK_MAX_PARTS         30u

struct bw_backup_part {
    const char *name;
    uint32_t offset;
    uint32_t len;
};

uint32_t bw_backup_footer_build(uint8_t *footer, size_t footer_cap,
                                const uint32_t *block_crc,
                                uint32_t block_count,
                                uint32_t created_at);
int bw_backup_footer_validate(const uint8_t *footer, size_t footer_len,
                              uint32_t *region_count_out);
int bw_backup_resolve_part(const char *id, struct bw_backup_part *out);

#endif