/* SPDX-License-Identifier: GPL-2.0-only */
/* BWMETA append-only log inside the dedicated 128 KiB metadata block.
 *
 * Each 4 KiB record has magic/version/seq/CRC and the 512-byte Slot 1 vendor
 * header snapshot. There are 32 record slots in 0x7ee0000..0x7efffff. A save
 * writes the next blank slot; only after wrapping (or finding a non-blank
 * slot) is the block erased and slot 0 reused. This avoids erasing the whole
 * metadata block on every update and survives a power cut before the record
 * CRC is fully programmed (previous records stay intact). */
#include "bw_board.h"
#include "bw_crc32.h"
#include "bw_flash.h"
#include "bw_layout.h"
#include "bw_meta.h"
#include "bw_nand.h"
#include "bw_util.h"

_Static_assert(BW_META_COPY_SIZE == 2u * BW_NAND_PAGE_SIZE,
               "BWMETA record must be two NAND pages");
_Static_assert(BW_META_SLOT_COUNT * BW_META_COPY_SIZE == BW_BWMETA_SIZE,
               "BWMETA record table must cover the BWMETA region");
_Static_assert(BW_BWMETA_SIZE == BW_FLASH_BLOCK_SIZE,
               "BWMETA must be one erase block");
_Static_assert((BW_BWMETA_OFFSET & (BW_FLASH_BLOCK_SIZE - 1u)) == 0u,
               "BWMETA offset must be block aligned");
_Static_assert(BW_BWMETA_OFFSET + BW_BWMETA_SIZE <= BW_FLASH_SIZE,
               "BWMETA region past flash end");

#define META_MAGIC_OFF      0x00u
#define META_VERSION_OFF    0x08u
#define META_SEQ_OFF        0x0cu
#define META_S1_VALID_OFF   0x10u
#define META_S1_CRC_OFF     0x14u
#define META_LAYOUT_OFF     0x18u
#define META_LAST_OP_OFF    0x1cu
#define META_LAST_RC_OFF    0x20u
#define META_LAST_MSG_OFF   0x24u
#define META_BUILD_ID_OFF   0x64u
#define META_S1_VHDR_OFF    0x80u
#define META_CRC_OFF        0xffcu

static const uint8_t meta_magic[8] = { 'B', 'W', 'M', 'E', 'T', 'A', '1', 0 };

static struct bw_meta g_meta;
static int g_meta_ready;
static int g_meta_idx = -1;
static uint8_t meta_buf[BW_META_COPY_SIZE];
static uint8_t meta_verify_buf[BW_META_COPY_SIZE];

static void put_le32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void put_field32(uint8_t *rec, uint32_t off, uint32_t v)
{
    put_le32(rec + off, v);
}

static void meta_encode(const struct bw_meta *m, uint8_t *rec)
{
    bw_memset(rec, 0, BW_META_COPY_SIZE);
    bw_memcpy(rec + META_MAGIC_OFF, meta_magic, sizeof(meta_magic));
    put_field32(rec, META_VERSION_OFF, BW_META_VERSION);
    put_field32(rec, META_SEQ_OFF, m->seq);
    put_field32(rec, META_S1_VALID_OFF, m->slot1_vhdr_valid);
    put_field32(rec, META_S1_CRC_OFF, m->slot1_vhdr_crc32);
    put_field32(rec, META_LAYOUT_OFF, m->layout_version);
    put_field32(rec, META_LAST_OP_OFF, m->last_op);
    put_field32(rec, META_LAST_RC_OFF, (uint32_t)m->last_rc);
    bw_strlcpy((char *)rec + META_LAST_MSG_OFF, m->last_msg,
               BW_META_LAST_MSG_LEN);
    bw_strlcpy((char *)rec + META_BUILD_ID_OFF, m->build_id,
               BW_META_BUILD_ID_LEN);
    bw_memcpy(rec + META_S1_VHDR_OFF, m->slot1_vhdr, 512);
    put_le32(rec + META_CRC_OFF, bw_crc32(rec, META_CRC_OFF));
}

static int meta_decode(const uint8_t *rec, struct bw_meta *m)
{
    uint32_t i;

    if (bw_memcmp(rec + META_MAGIC_OFF, meta_magic, sizeof(meta_magic)) != 0)
        return -1;
    if (bw_le32(rec + META_VERSION_OFF) != BW_META_VERSION)
        return -2;
    if (bw_crc32(rec, META_CRC_OFF) != bw_le32(rec + META_CRC_OFF))
        return -3;
    bw_memset(m, 0, sizeof(*m));
    m->seq = bw_le32(rec + META_SEQ_OFF);
    m->slot1_vhdr_valid = bw_le32(rec + META_S1_VALID_OFF);
    m->slot1_vhdr_crc32 = bw_le32(rec + META_S1_CRC_OFF);
    m->layout_version = bw_le32(rec + META_LAYOUT_OFF);
    m->last_op = bw_le32(rec + META_LAST_OP_OFF);
    m->last_rc = (int32_t)bw_le32(rec + META_LAST_RC_OFF);
    for (i = 0; i < BW_META_LAST_MSG_LEN - 1u &&
                rec[META_LAST_MSG_OFF + i]; i++)
        m->last_msg[i] = (char)rec[META_LAST_MSG_OFF + i];
    m->last_msg[i] = 0;
    for (i = 0; i < BW_META_BUILD_ID_LEN - 1u &&
                rec[META_BUILD_ID_OFF + i]; i++)
        m->build_id[i] = (char)rec[META_BUILD_ID_OFF + i];
    m->build_id[i] = 0;
    bw_memcpy(m->slot1_vhdr, rec + META_S1_VHDR_OFF, 512);
    return 0;
}

const struct bw_meta *bw_meta_get(void)
{
    return &g_meta;
}

uint32_t bw_meta_slot_index(void)
{
    return g_meta_idx < 0 ? 0xffffffffu : (uint32_t)g_meta_idx;
}

static uint32_t slot_offset(uint32_t idx)
{
    if (idx >= BW_META_SLOT_COUNT)
        return 0xffffffffu;
    return BW_BWMETA_OFFSET + idx * BW_META_COPY_SIZE;
}

int bw_meta_copy_slot1_from_flash(void)
{
    uint8_t vhdr[512];

    if (bw_flash_validate_slot_header(BW_SLOT1_VHDR_OFFSET, 0x00700000u, 0) != 0)
        return -1;
    if (bw_nand_read(BW_SLOT1_VHDR_OFFSET, vhdr, sizeof(vhdr)) != 0)
        return -2;
    bw_memcpy(g_meta.slot1_vhdr, vhdr, sizeof(vhdr));
    g_meta.slot1_vhdr_crc32 = bw_crc32(vhdr, sizeof(vhdr));
    g_meta.slot1_vhdr_valid = 1u;
    return 0;
}

int bw_meta_set_slot1_vhdr(const uint8_t vhdr[512])
{
    if (!vhdr)
        return -1;
    bw_memcpy(g_meta.slot1_vhdr, vhdr, 512);
    g_meta.slot1_vhdr_crc32 = bw_crc32(vhdr, 512);
    g_meta.slot1_vhdr_valid = 1u;
    return 0;
}

static void meta_defaults(void)
{
    bw_memset(&g_meta, 0, sizeof(g_meta));
    g_meta.layout_version = 1u;
    bw_strlcpy(g_meta.build_id, BW_BUILD_ID, sizeof(g_meta.build_id));
    (void)bw_meta_copy_slot1_from_flash();
}

int bw_meta_init(void)
{
    int best = -1;
    uint32_t best_seq = 0;
    uint32_t i;
    struct bw_meta tmp;

    if (g_meta_ready)
        return 0;
    for (i = 0; i < BW_META_SLOT_COUNT; i++) {
        if (bw_nand_read(slot_offset(i), meta_buf, sizeof(meta_buf)) != 0)
            continue;
        if (meta_decode(meta_buf, &tmp) != 0)
            continue;
        if (best < 0 || tmp.seq >= best_seq) {
            best = (int)i;
            best_seq = tmp.seq;
            g_meta = tmp;
        }
    }
    if (best >= 0) {
        g_meta_idx = best;
        g_meta_ready = 1;
        return 0;
    }
    g_meta_idx = -1;
    meta_defaults();
    g_meta_ready = 1;
    g_meta.seq = 0;
    g_meta.last_op = BW_META_OP_INIT;
    g_meta.last_rc = 0;
    bw_strlcpy(g_meta.last_msg, "meta initialized", sizeof(g_meta.last_msg));
    return bw_meta_save();
}

int bw_meta_save(void)
{
    uint32_t next, i;
    uint8_t probe[32];
    int need_erase = 0, rc;

    if (!g_meta_ready)
        return -1;
#ifdef BW_WRITE_DISABLED
    return -98;
#else
    if (!bw_layout_write_allowed(BW_BWMETA_OFFSET, BW_BWMETA_SIZE,
                                 BW_WRITE_META))
        return -2;
    g_meta.seq++;
    if (!g_meta.seq)
        g_meta.seq = 1;
    next = g_meta_idx < 0 ? 0u : ((uint32_t)g_meta_idx + 1u) % BW_META_SLOT_COUNT;
    if (next == 0u && g_meta_idx >= 0)
        need_erase = 1;
    if (!need_erase) {
        rc = bw_nand_read(slot_offset(next), probe, sizeof(probe));
        if (rc)
            return -10 + rc;
        for (i = 0; i < sizeof(probe); i++) {
            if (probe[i] != 0xffu) {
                need_erase = 1;
                break;
            }
        }
    }
    if (need_erase) {
        rc = bw_nand_erase_block(BW_BWMETA_OFFSET);
        if (rc)
            return -20 + rc;
        next = 0u;
    }
    meta_encode(&g_meta, meta_buf);
    rc = bw_nand_write_page(slot_offset(next), meta_buf);
    if (rc)
        return -30 + rc;
    rc = bw_nand_write_page(slot_offset(next) + BW_NAND_PAGE_SIZE,
                            meta_buf + BW_NAND_PAGE_SIZE);
    if (rc)
        return -40 + rc;
    /* Verify the whole 4 KiB record, including page 1 where the CRC lives, so
     * a partially-programmed record (e.g. power loss) is never treated as the
     * active commit in RAM. */
    rc = bw_nand_read(slot_offset(next), meta_verify_buf, sizeof(meta_verify_buf));
    if (rc)
        return -50 + rc;
    if (bw_memcmp(meta_verify_buf, meta_buf, sizeof(meta_buf)) != 0)
        return -60;
    g_meta_idx = (int)next;
    return 0;
#endif
}

int bw_meta_note(uint32_t op, int rc, const char *msg)
{
    g_meta.last_op = op;
    g_meta.last_rc = rc;
    if (msg)
        bw_strlcpy(g_meta.last_msg, msg, sizeof(g_meta.last_msg));
    else
        g_meta.last_msg[0] = 0;
    return bw_meta_save();
}