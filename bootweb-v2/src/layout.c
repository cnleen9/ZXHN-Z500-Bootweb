/* SPDX-License-Identifier: GPL-2.0-only */
/* Fixed flash whitelist. No caller-provided arbitrary offsets are trusted:
 * every write must fit completely inside an entry with the matching class. */
#include "bw_board.h"
#include "bw_layout.h"
#include "bw_util.h"

/* Compile-time guard for the critical Slot C / BWMETA / tail geometry. */
_Static_assert(BW_SLOTC_HDR_OFFSET + BW_SLOTC_HDR_SIZE == BW_SLOTC_PAYLOAD_OFFSET,
               "slot C payload offset mismatch");
_Static_assert(BW_SLOTC_PAYLOAD_OFFSET + BW_SLOTC_PAYLOAD_MAX == BW_BWMETA_OFFSET,
               "slot C payload would reach BWMETA");
_Static_assert(BW_SLOTC_OFFSET + BW_SLOTC_IMAGE_SIZE == BW_BWMETA_OFFSET,
               "slot C bootweb crosses into BWMETA");
_Static_assert(BW_SLOTC_HDR_SIZE + BW_SLOTC_PAYLOAD_MAX == BW_SLOTC_IMAGE_SIZE,
               "bootweb image size mismatch");
_Static_assert(BW_SLOTC_UBOOT_OFFSET + BW_SLOTC_UBOOT_SIZE == BW_SLOTC_OFFSET,
               "slot C U-Boot area crosses into bootweb block");
_Static_assert(BW_SLOTC_UBOOT_OFFSET == 0x07e00000u &&
               BW_SLOTC_UBOOT_SIZE == 0x000c0000u,
               "slot C U-Boot A/B reservation mismatch");
_Static_assert(BW_BWMETA_OFFSET + BW_BWMETA_SIZE == 0x07f00000u,
               "BWMETA end mismatch");
_Static_assert(BW_SLOTC_OFFSET + BW_SLOTC_IMAGE_SIZE + BW_BWMETA_SIZE ==
               0x07f00000u, "slot C bootweb/BWMETA reservation mismatch");
_Static_assert((BW_BWMETA_OFFSET & (BW_FLASH_BLOCK_SIZE - 1u)) == 0u,
               "BWMETA not block aligned");
_Static_assert(BW_BWMETA_SIZE == BW_FLASH_BLOCK_SIZE,
               "BWMETA must be one erase block");
_Static_assert(BW_KERNEL2_OFFSET + BW_KERNEL2_SIZE == BW_SLOT2_FS_OFFSET,
               "kernel2 crosses slot2 fs copy");
_Static_assert(BW_SLOT2_FS_OFFSET + BW_SLOT2_FS_SIZE == BW_SLOT2_VHDR_OFFSET,
               "slot2 fs copy crosses vhdr");
_Static_assert(BW_SLOT2_VHDR_OFFSET + 0x00020000u == BW_OPENWRT_OFFSET,
               "slot2 vhdr crosses openwrt");
_Static_assert(BW_OPENWRT_OFFSET + BW_OPENWRT_SIZE == 0x03c00000u,
               "openwrt crosses rootfs_data");

/* Fixed flash whitelist. No caller-provided arbitrary offsets are trusted:
 * every write must fit completely inside an entry with the matching class.
 * Note: 0x01b00000..0x02000000 is an unassigned 5 MiB gap; because it has no
 * writable entry in this table, bw_layout_write_allowed() rejects it too. */
static const struct bw_flash_region regions[] = {
    { "mtd1_bootloader", 0x00000000u, 0x00100000u, BW_REGION_PROTECTED | BW_REGION_HIDDEN, 0 },
    { "tag",             0x00100000u, 0x00100000u, BW_REGION_PROTECTED, 0 },
    { "wifi",            0x00200000u, 0x00100000u, BW_REGION_PROTECTED, 0 },
    { "usercfg",         0x00300000u, 0x00200000u, BW_REGION_PROTECTED, 0 },
    { "defcfg",          0x00500000u, 0x00200000u, BW_REGION_PROTECTED, 0 },
    { "kernel1",         0x00700000u, 0x00380000u, BW_REGION_PROTECTED, 0 },
    { "rootfs",          0x00a80000u, 0x01060000u, BW_REGION_PROTECTED, 0 },
    { "slot1_commit",    0x01ae0000u, 0x00020000u, BW_REGION_WRITABLE, BW_WRITE_GENERIC },
    { "kernel2",         0x02000000u, 0x00380000u, BW_REGION_WRITABLE, BW_WRITE_GENERIC },
    { "slot2_fs_copy",   0x02380000u, 0x01060000u, BW_REGION_PROTECTED | BW_REGION_HIDDEN, 0 },
    { "slot2_vhdr",      0x033e0000u, 0x00020000u, BW_REGION_WRITABLE, BW_WRITE_GENERIC },
    { "openwrt",         0x03400000u, 0x00800000u, BW_REGION_WRITABLE, BW_WRITE_GENERIC },
    { "rootfs_data",     0x03c00000u, 0x04200000u, BW_REGION_PROTECTED, 0 },
    { "slot_c_uboot",    0x07e00000u, 0x000c0000u, BW_REGION_PROTECTED | BW_REGION_HIDDEN, 0 },
    { "slot_c_bootweb",  0x07ec0000u, 0x00020000u, BW_REGION_WRITABLE | BW_REGION_HIDDEN, BW_WRITE_SLOTC },
    { "bwmeta",          0x07ee0000u, 0x00020000u, BW_REGION_WRITABLE | BW_REGION_HIDDEN, BW_WRITE_META },
    { "slot_b",          0x07f00000u, 0x00100000u, BW_REGION_PROTECTED | BW_REGION_HIDDEN, 0 },
};

const struct bw_flash_region *bw_layout_regions(unsigned *count)
{
    if (count)
        *count = (unsigned)(sizeof(regions) / sizeof(regions[0]));
    return regions;
}

const struct bw_flash_region *bw_layout_find(const char *name)
{
    unsigned i, n;
    const struct bw_flash_region *r = bw_layout_regions(&n);
    if (!name)
        return 0;
    for (i = 0; i < n; i++) {
        if (bw_strcmp(r[i].name, name) == 0)
            return &r[i];
    }
    return 0;
}

static int region_sane(const struct bw_flash_region *r)
{
    if (!r || !r->name || !r->name[0] || !r->size)
        return 0;
    if (r->offset > BW_FLASH_SIZE || r->size > BW_FLASH_SIZE - r->offset)
        return 0;
    /* Region granularity is one NAND erase block so erase loops cannot cross
     * into an adjacent protected region. */
    if (((r->offset | r->size) & (BW_FLASH_BLOCK_SIZE - 1u)) != 0u)
        return 0;
    if (r->flags & BW_REGION_WRITABLE) {
        if ((r->flags & BW_REGION_PROTECTED) || r->write_class == 0)
            return 0;
    } else {
        if (r->write_class != 0u || !(r->flags & BW_REGION_PROTECTED))
            return 0;
    }
    return 1;
}

int bw_layout_self_check(void)
{
    unsigned i, j, n;
    const struct bw_flash_region *r = bw_layout_regions(&n);

    if (!r || !n)
        return -1;
    for (i = 0; i < n; i++) {
        uint32_t ai = r[i].offset, bi = r[i].offset + r[i].size;
        if (!region_sane(&r[i]))
            return -2;
        for (j = 0; j < i; j++) {
            uint32_t aj = r[j].offset, bj = r[j].offset + r[j].size;
            if (ai < bj && aj < bi)
                return -3;
        }
    }
    return 0;
}

int bw_layout_span_in_region(const char *name, uint32_t offset, uint32_t len)
{
    const struct bw_flash_region *r = bw_layout_find(name);
    uint32_t end;
    if (!r || !len || !region_sane(r))
        return 0;
    end = r->offset + r->size;
    if (offset < r->offset || offset >= end)
        return 0;
    if (len > end - offset)
        return 0;
    return 1;
}

int bw_layout_write_allowed(uint32_t offset, uint32_t len,
                            enum bw_write_class cls)
{
    unsigned i, n;
    const struct bw_flash_region *r = bw_layout_regions(&n);
    if (!len || cls == 0 || offset > BW_FLASH_SIZE ||
        len > BW_FLASH_SIZE - offset)
        return 0;
    if (bw_layout_self_check() != 0)
        return 0;
    for (i = 0; i < n; i++) {
        uint32_t end;
        if (r[i].write_class != (uint8_t)cls)
            continue;
        if (!(r[i].flags & BW_REGION_WRITABLE) ||
            (r[i].flags & BW_REGION_PROTECTED))
            continue;
        end = r[i].offset + r[i].size;
        if (offset >= r[i].offset && offset < end &&
            len <= end - offset)
            return 1;
    }
    return 0;
}

int bw_layout_overlaps_protected(uint32_t offset, uint32_t len)
{
    unsigned i, n;
    const struct bw_flash_region *r = bw_layout_regions(&n);
    if (!len || offset > BW_FLASH_SIZE || len > BW_FLASH_SIZE - offset)
        return 1;
    for (i = 0; i < n; i++) {
        uint32_t a = r[i].offset, b = r[i].offset + r[i].size;
        uint32_t end = offset + len;
        if ((r[i].flags & BW_REGION_PROTECTED) && offset < b && end > a)
            return 1;
    }
    return 0;
}