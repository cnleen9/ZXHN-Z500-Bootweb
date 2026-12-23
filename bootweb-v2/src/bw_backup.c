/* SPDX-License-Identifier: GPL-2.0-only */
/* .bwbak footer builder/validator and backup partition name resolver. */
#include "bw_board.h"
#include "bw_backup.h"
#include "bw_crc32.h"
#include "bw_layout.h"
#include "bw_util.h"

static const uint8_t bak_magic[8] = { 'B', 'W', 'B', 'A', 'K', '1', 0, 0 };

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xffu);
    p[1] = (uint8_t)((v >> 8) & 0xffu);
    p[2] = (uint8_t)((v >> 16) & 0xffu);
    p[3] = (uint8_t)((v >> 24) & 0xffu);
}

uint32_t bw_backup_footer_build(uint8_t *footer, size_t footer_cap,
                                const uint32_t *block_crc,
                                uint32_t block_count,
                                uint32_t created_at)
{
    const struct bw_flash_region *regions;
    unsigned count = 0, i;
    uint32_t crc;

    if (!footer || footer_cap < BWBAK_FOOTER_SIZE || !block_crc ||
        block_count != BW_FLASH_BLOCK_COUNT)
        return 0;
    regions = bw_layout_regions(&count);
    if (!regions || count > BWBAK_MAX_PARTS)
        return 0;

    bw_memset(footer, 0, BWBAK_FOOTER_SIZE);
    bw_memcpy(footer, bak_magic, sizeof(bak_magic));
    put_le32(footer + 0x08, 1u); /* version */
    put_le32(footer + 0x0c, BW_FLASH_SIZE);
    put_le32(footer + 0x10, BW_FLASH_BLOCK_SIZE);
    put_le32(footer + 0x14, block_count);
    put_le32(footer + 0x18, created_at);
    put_le32(footer + 0x1c, count);
    put_le32(footer + 0x20, BWBAK_PART_TBL_OFF);
    put_le32(footer + 0x24, BWBAK_BLOCK_CRC_OFF);
    put_le32(footer + 0x28, BWBAK_FOOTER_SIZE);

    for (i = 0; i < count; i++) {
        uint8_t *e = footer + BWBAK_PART_TBL_OFF + i * BWBAK_PART_ENTRY_SIZE;
        bw_strlcpy((char *)e, regions[i].name, 16);
        put_le32(e + 16, regions[i].offset);
        put_le32(e + 20, regions[i].size);
        put_le32(e + 24, regions[i].flags);
        put_le32(e + 28, regions[i].write_class);
    }
    for (i = 0; i < block_count; i++)
        put_le32(footer + BWBAK_BLOCK_CRC_OFF + i * 4u, block_crc[i]);

    crc = bw_crc32(footer, BWBAK_FOOTER_SIZE);
    put_le32(footer + BWBAK_FOOTER_CRC_OFF, crc);
    return crc;
}

int bw_backup_footer_validate(const uint8_t *footer, size_t footer_len,
                              uint32_t *region_count_out)
{
    uint32_t stored, calc, count;

    if (!footer || footer_len != BWBAK_FOOTER_SIZE)
        return -1;
    if (bw_memcmp(footer, bak_magic, sizeof(bak_magic)) != 0)
        return -2;
    if (bw_le32(footer + 0x08) != 1u ||
        bw_le32(footer + 0x0c) != BW_FLASH_SIZE ||
        bw_le32(footer + 0x10) != BW_FLASH_BLOCK_SIZE ||
        bw_le32(footer + 0x14) != BW_FLASH_BLOCK_COUNT ||
        bw_le32(footer + 0x20) != BWBAK_PART_TBL_OFF ||
        bw_le32(footer + 0x24) != BWBAK_BLOCK_CRC_OFF ||
        bw_le32(footer + 0x28) != BWBAK_FOOTER_SIZE)
        return -3;
    count = bw_le32(footer + 0x1c);
    if (count > BWBAK_MAX_PARTS)
        return -4;
    stored = bw_le32(footer + BWBAK_FOOTER_CRC_OFF);
    {
        static const uint8_t zero4[4] = { 0, 0, 0, 0 };
        calc = bw_crc32_update(0, footer, BWBAK_FOOTER_CRC_OFF);
        calc = bw_crc32_update(calc, zero4, 4);
        calc = bw_crc32_update(calc, footer + BWBAK_FOOTER_CRC_OFF + 4,
                               BWBAK_FOOTER_SIZE - BWBAK_FOOTER_CRC_OFF - 4);
    }
    if (stored != calc)
        return -5;
    if (region_count_out)
        *region_count_out = count;
    return 0;
}

int bw_backup_resolve_part(const char *id, struct bw_backup_part *out)
{
    const struct bw_flash_region *regions;
    unsigned count = 0, i;
    char name[24];
    size_t n;

    if (!id || !out || !id[0])
        return -1;
    n = bw_strlen(id);
    /* Allow callers to append ".bin" in download URLs/names. */
    if (n > 4 && bw_strcmp(id + n - 4, ".bin") == 0)
        n -= 4;
    if (!n || n >= sizeof(name))
        return -1;
    bw_memcpy(name, id, n);
    name[n] = 0;

    if (bw_strcmp(name, "slot1-vhdr") == 0 || bw_strcmp(name, "slot1_vhdr") == 0) {
        out->name = "slot1-vhdr";
        out->offset = BW_SLOT1_VHDR_OFFSET;
        out->len = BW_VHDR_SIZE;
        return 0;
    }
    if (bw_strcmp(name, "slot2-vhdr") == 0 || bw_strcmp(name, "slot2_vhdr") == 0) {
        out->name = "slot2-vhdr";
        out->offset = BW_SLOT2_VHDR_OFFSET;
        out->len = BW_VHDR_SIZE;
        return 0;
    }
    regions = bw_layout_regions(&count);
    for (i = 0; i < count; i++) {
        if (bw_strcmp(name, regions[i].name) == 0) {
            out->name = regions[i].name;
            out->offset = regions[i].offset;
            out->len = regions[i].size;
            return 0;
        }
    }
    return -2;
}