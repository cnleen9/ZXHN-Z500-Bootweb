/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_META_H
#define BW_META_H

#include <stdint.h>

#define BW_META_VERSION       1u
#define BW_META_COPY_SIZE     0x1000u /* 4 KiB record, 2 NAND pages */
#define BW_META_SLOT_COUNT    32u     /* 128 KiB block / 4 KiB */
#define BW_META_BUILD_ID_LEN  16u
#define BW_META_LAST_MSG_LEN  64u

#define BW_META_OP_NONE          0u
#define BW_META_OP_INIT          1u
#define BW_META_OP_SWITCH_STOCK  2u
#define BW_META_OP_SWITCH_ZWRT   3u
#define BW_META_OP_SYSUPGRADE    4u
#define BW_META_OP_SELF_UPGRADE  5u

struct bw_meta {
    uint32_t seq;
    uint32_t slot1_vhdr_valid;
    uint32_t slot1_vhdr_crc32;
    uint32_t layout_version;
    uint32_t last_op;
    int32_t  last_rc;
    char     last_msg[BW_META_LAST_MSG_LEN];
    char     build_id[BW_META_BUILD_ID_LEN];
    uint8_t  slot1_vhdr[512];
};

int bw_meta_init(void);
const struct bw_meta *bw_meta_get(void);
int bw_meta_save(void);
int bw_meta_set_slot1_vhdr(const uint8_t vhdr[512]);
int bw_meta_note(uint32_t op, int rc, const char *msg);
int bw_meta_copy_slot1_from_flash(void);
uint32_t bw_meta_slot_index(void);

#endif