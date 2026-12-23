/* SPDX-License-Identifier: GPL-2.0-only */
#include "bw_crc32.h"

typedef uint32_t __attribute__((may_alias)) bw_crc_u32;

static uint32_t crc_table[4][256];
static int crc_table_ready;

static void crc_init(void)
{
    uint32_t i;

    for (i = 0; i < 256; i++) {
        uint32_t c = i;
        int k;
        for (k = 0; k < 8; k++)
            c = (c & 1u) ? (0xedb88320u ^ (c >> 1)) : (c >> 1);
        crc_table[0][i] = c;
    }
    for (i = 0; i < 256; i++) {
        uint32_t c = crc_table[0][i];
        int k;
        for (k = 1; k < 4; k++) {
            c = crc_table[0][c & 0xffu] ^ (c >> 8);
            crc_table[k][i] = c;
        }
    }
    crc_table_ready = 1;
}

uint32_t bw_crc32_update(uint32_t crc, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;

    if (!crc_table_ready)
        crc_init();
    crc = ~crc;
    while (len >= 4u) {
        uint32_t w;
        if (((uintptr_t)p & 3u) == 0u) {
            w = *(const bw_crc_u32 *)p;
        } else {
            w = (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        }
        crc ^= w;
        crc = crc_table[3][crc & 0xffu] ^
              crc_table[2][(crc >> 8) & 0xffu] ^
              crc_table[1][(crc >> 16) & 0xffu] ^
              crc_table[0][crc >> 24];
        p += 4;
        len -= 4u;
    }
    while (len--)
        crc = (crc >> 8) ^ crc_table[0][(crc ^ *p++) & 0xffu];
    return ~crc;
}

uint32_t bw_crc32(const void *data, size_t len)
{
    return bw_crc32_update(0, data, len);
}