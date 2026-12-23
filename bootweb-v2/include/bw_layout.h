/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_LAYOUT_H
#define BW_LAYOUT_H

#include <stdint.h>

enum bw_write_class {
    BW_WRITE_GENERIC = 1, /* openwrt, kernel2, slot2_vhdr, slot1_commit */
    BW_WRITE_SLOTC   = 2, /* slot C header+payload area (self-upgrade) */
    BW_WRITE_META    = 3  /* private BWMETA block */
};

#define BW_REGION_PROTECTED 0x01u
#define BW_REGION_HIDDEN    0x02u
#define BW_REGION_WRITABLE  0x04u

struct bw_flash_region {
    const char *name;
    uint32_t offset;
    uint32_t size;
    uint8_t flags;
    uint8_t write_class; /* 0 if never written by generic service */
};

const struct bw_flash_region *bw_layout_regions(unsigned *count);
const struct bw_flash_region *bw_layout_find(const char *name);
int bw_layout_self_check(void);
int bw_layout_span_in_region(const char *name, uint32_t offset, uint32_t len);
int bw_layout_write_allowed(uint32_t offset, uint32_t len,
                            enum bw_write_class cls);
int bw_layout_overlaps_protected(uint32_t offset, uint32_t len);

#endif