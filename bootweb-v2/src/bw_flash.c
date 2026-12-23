/* SPDX-License-Identifier: GPL-2.0-only */
/* Fixed-region flash erase/program/verify helpers. Only regions marked
 * writable in bw_layout.c can be touched; callers never pass raw offsets for
 * erase/program except through a named region entry. */
#include "bw_board.h"
#include "bw_crc32.h"
#include "bw_flash.h"
#include "bw_layout.h"
#include "bw_nand.h"
#include "bw_util.h"
#include "bw_zswc.h"

static uint8_t page_buf[BW_NAND_PAGE_SIZE];

static int vhdr_struct_ok(const uint8_t vhdr[512])
{
    static const uint8_t marker[16] = {
        0x33, 0x33, 0x33, 0x33, 0x66, 0x66, 0x66, 0x66,
        0x99, 0x99, 0x99, 0x99, 0xcc, 0xcc, 0xcc, 0xcc
    };
    uint32_t i;

    for (i = 0; i < 512; i++) {
        if (vhdr[i] != 0xffu)
            break;
    }
    if (i == 512)
        return 0; /* erased */
    if (bw_le32(vhdr + 0x30) != 0x013e0000u)
        return 0;
    if (bw_le32(vhdr + BW_VHDR_KERNEL_CRC_LEN_OFS) != BW_VHDR_KERNEL_CRC_LEN)
        return 0;
    if (bw_memcmp(vhdr + BW_VHDR_SLOT_MARKER_OFS, marker, sizeof(marker)) != 0)
        return 0;
    if (bw_crc32(vhdr, BW_VHDR_HDR_CRC1_OFS) !=
        bw_le32(vhdr + BW_VHDR_HDR_CRC1_OFS))
        return 0;
    if (bw_crc32(vhdr, BW_VHDR_HDR_CRC2_OFS) !=
        bw_le32(vhdr + BW_VHDR_HDR_CRC2_OFS))
        return 0;
    return 1;
}

int bw_flash_program(uint32_t offset, const void *src, uint32_t len)
{
    const uint8_t *in = (const uint8_t *)src;
    uint32_t done = 0;

    if (!src || !len || offset > BW_FLASH_SIZE || len > BW_FLASH_SIZE - offset)
        return -1;
    while (done < len) {
        uint32_t pos = offset + done;
        uint32_t page_base = pos & ~(BW_NAND_PAGE_SIZE - 1u);
        uint32_t in_page = pos & (BW_NAND_PAGE_SIZE - 1u);
        uint32_t chunk = BW_NAND_PAGE_SIZE - in_page;
        int rc;

        if (chunk > len - done)
            chunk = len - done;
        bw_memset(page_buf, 0xff, sizeof(page_buf));
        bw_memcpy(page_buf + in_page, in + done, chunk);
        rc = bw_nand_write_page(page_base, page_buf);
        if (rc)
            return -20 + rc;
        done += chunk;
    }
    return 0;
}

int bw_flash_verify(uint32_t offset, const void *src, uint32_t len)
{
    const uint8_t *in = (const uint8_t *)src;
    uint32_t done = 0;

    if (!src || !len || offset > BW_FLASH_SIZE || len > BW_FLASH_SIZE - offset)
        return -1;
    while (done < len) {
        uint32_t chunk = len - done;
        int rc;
        if (chunk > BW_NAND_PAGE_SIZE)
            chunk = BW_NAND_PAGE_SIZE;
        rc = bw_nand_read(offset + done, page_buf, chunk);
        if (rc)
            return -10 + rc;
        if (bw_memcmp(page_buf, in + done, chunk) != 0)
            return -30;
        done += chunk;
    }
    return 0;
}

int bw_flash_region_crc(uint32_t offset, uint32_t len, uint32_t *crc_out)
{
    return bw_nand_read_crc(offset, len, crc_out);
}

int bw_flash_erase_region(const char *name)
{
#ifdef BW_WRITE_DISABLED
    (void)name;
    return -98;
#else
    const struct bw_flash_region *r = bw_layout_find(name);
    uint32_t off, end;

    if (!r || r->offset > BW_FLASH_SIZE ||
        r->size > BW_FLASH_SIZE - r->offset)
        return -2;
    if (!(r->flags & BW_REGION_WRITABLE) ||
        (r->flags & BW_REGION_PROTECTED) || r->write_class == 0)
        return -2;
    if (((r->offset | r->size) & (BW_FLASH_BLOCK_SIZE - 1u)) != 0u)
        return -3;
    if (!bw_layout_write_allowed(r->offset, r->size, r->write_class))
        return -4;
    off = r->offset;
    end = r->offset + r->size;
    while (off < end) {
        int rc = bw_nand_erase_block(off);
        if (rc)
            return -40 + rc;
        off += BW_FLASH_BLOCK_SIZE;
    }
    return 0;
#endif
}

#ifndef BW_WRITE_DISABLED
int bw_flash_write_region_offset(const char *name, uint32_t rel_off,
                                 const void *src, uint32_t len)
{
    const struct bw_flash_region *r = bw_layout_find(name);
    int rc;

    if (!r || !src || !len)
        return -1;
    if (r->offset > BW_FLASH_SIZE ||
        r->size > BW_FLASH_SIZE - r->offset)
        return -2;
    if (!(r->flags & BW_REGION_WRITABLE) ||
        (r->flags & BW_REGION_PROTECTED) || r->write_class == 0)
        return -2;
    if (rel_off > r->size || len > r->size - rel_off)
        return -3;
    /* Region erase loops are block-granular; program target must be a page
     * boundary so a padded last page can never cross the region end. */
    if (((r->offset + rel_off) & (BW_NAND_PAGE_SIZE - 1u)) != 0u)
        return -3;
    if (!bw_layout_write_allowed(r->offset, r->size, r->write_class))
        return -4;
    if (!bw_layout_write_allowed(r->offset + rel_off, len, r->write_class))
        return -4;
    rc = bw_flash_erase_region(name);
    if (rc)
        return rc;
    rc = bw_flash_program(r->offset + rel_off, src, len);
    if (rc)
        return -50 + rc;
    rc = bw_flash_verify(r->offset + rel_off, src, len);
    if (rc)
        return -70 + rc;
    return 0;
}
#else
int bw_flash_write_region_offset(const char *name, uint32_t rel_off,
                                 const void *src, uint32_t len)
{
    (void)name; (void)rel_off; (void)src; (void)len;
    return -98; /* write disabled build */
}
#endif

int bw_flash_write_region(const char *name, const void *src, uint32_t len)
{
    const struct bw_flash_region *r = bw_layout_find(name);
    if (!r)
        return -1;
    return bw_flash_write_region_offset(name, 0, src, len);
}

#ifndef BW_WRITE_DISABLED
int bw_flash_write_slotc_image(const uint8_t *img, uint32_t len)
{
    uint32_t block_off;
    uint32_t first_payload_len;
    struct bw_zswc_info info;
    int rc;

    if (!img || len <= BW_SLOTC_HDR_SIZE || len > BW_SLOTC_IMAGE_SIZE)
        return -1;
    /* Defense in depth: only a valid ZSWC v2 image whose declared payload
     * length exactly matches the upload can ever reach the flash writer. */
    rc = bw_zswc_check_payload(img, img + BW_SLOTC_HDR_SIZE,
                               len - BW_SLOTC_HDR_SIZE, &info);
    if (rc || info.payload_len != len - BW_SLOTC_HDR_SIZE)
        return -2;
    if (!bw_layout_write_allowed(BW_SLOTC_OFFSET, len, BW_WRITE_SLOTC))
        return -3;
    if (len > BW_SLOTC_IMAGE_SIZE ||
        BW_SLOTC_OFFSET + BW_SLOTC_IMAGE_SIZE > BW_BWMETA_OFFSET)
        return -3;

    /* 1) Blocks after the first one (offset >= 0x20000 in the image). */
    for (block_off = BW_FLASH_BLOCK_SIZE; block_off < len;
         block_off += BW_FLASH_BLOCK_SIZE) {
        uint32_t flash_off = BW_SLOTC_OFFSET + block_off;
        uint32_t chunk = len - block_off;
        if (chunk > BW_FLASH_BLOCK_SIZE)
            chunk = BW_FLASH_BLOCK_SIZE;
        if (!bw_layout_write_allowed(flash_off, BW_FLASH_BLOCK_SIZE,
                                     BW_WRITE_SLOTC))
            return -9;
        rc = bw_nand_erase_block(flash_off);
        if (rc)
            return -10 + rc;
        rc = bw_flash_program(flash_off, img + block_off, chunk);
        if (rc)
            return -20 + rc;
        rc = bw_flash_verify(flash_off, img + block_off, chunk);
        if (rc)
            return -30 + rc;
    }

    /* 2) First block: erase, program payload pages 1..63, verify, then
     *    program page 0 with the 2 KiB header as the final commit step. */
    rc = bw_nand_erase_block(BW_SLOTC_OFFSET);
    if (rc)
        return -40 + rc;
    first_payload_len = len - BW_SLOTC_HDR_SIZE;
    if (first_payload_len > BW_FLASH_BLOCK_SIZE - BW_SLOTC_HDR_SIZE)
        first_payload_len = BW_FLASH_BLOCK_SIZE - BW_SLOTC_HDR_SIZE;
    if (first_payload_len) {
        if (!bw_layout_write_allowed(BW_SLOTC_PAYLOAD_OFFSET,
                                     first_payload_len, BW_WRITE_SLOTC))
            return -49;
        rc = bw_flash_program(BW_SLOTC_HDR_OFFSET + BW_SLOTC_HDR_SIZE,
                              img + BW_SLOTC_HDR_SIZE, first_payload_len);
        if (rc)
            return -50 + rc;
        rc = bw_flash_verify(BW_SLOTC_HDR_OFFSET + BW_SLOTC_HDR_SIZE,
                             img + BW_SLOTC_HDR_SIZE, first_payload_len);
        if (rc)
            return -60 + rc;
    }
    if (!bw_layout_write_allowed(BW_SLOTC_HDR_OFFSET, BW_SLOTC_HDR_SIZE,
                                 BW_WRITE_SLOTC))
        return -69;
    rc = bw_nand_write_page(BW_SLOTC_HDR_OFFSET, img);
    if (rc)
        return -70 + rc;
    rc = bw_flash_verify(BW_SLOTC_HDR_OFFSET, img, BW_SLOTC_HDR_SIZE);
    if (rc)
        return -80 + rc;
    return 0;
}
#else
int bw_flash_write_slotc_image(const uint8_t *img, uint32_t len)
{
    (void)img; (void)len;
    return -98;
}
#endif

int bw_flash_validate_vhdr_blob(const uint8_t vhdr[512], uint32_t kernel_off,
                                int check_kernel_crc)
{
    static const uint8_t uimg_magic[4] = { 0x27, 0x05, 0x19, 0x56 };
    uint8_t magic[4];
    uint32_t crc;
    int rc;

    if (!vhdr || !vhdr_struct_ok(vhdr))
        return -1;
    if (kernel_off > BW_FLASH_SIZE ||
        BW_UIMAGE_OFFSET + BW_VHDR_KERNEL_CRC_LEN > BW_FLASH_SIZE - kernel_off)
        return -2;
    rc = bw_nand_read(kernel_off + BW_UIMAGE_OFFSET, magic, sizeof(magic));
    if (rc)
        return -10 + rc;
    if (bw_memcmp(magic, uimg_magic, sizeof(magic)) != 0)
        return -3;
    if (!check_kernel_crc)
        return 0;
    rc = bw_nand_read_crc(kernel_off + BW_UIMAGE_OFFSET,
                          BW_VHDR_KERNEL_CRC_LEN, &crc);
    if (rc)
        return -20 + rc;
    if (crc != bw_le32(vhdr + BW_VHDR_KERNEL_CRC_OFS))
        return -4;
    return 0;
}

int bw_flash_validate_slot_header(uint32_t vhdr_off, uint32_t kernel_off,
                                  int check_kernel_crc)
{
    uint8_t vhdr[BW_VHDR_SIZE];
    int rc = 0;
    if (vhdr_off > BW_FLASH_SIZE ||
        BW_VHDR_SIZE > BW_FLASH_SIZE - vhdr_off)
        return -1;
    rc = bw_nand_read(vhdr_off, vhdr, sizeof(vhdr));
    if (rc)
        return -10 + rc;
    return bw_flash_validate_vhdr_blob(vhdr, kernel_off, check_kernel_crc);
}

int bw_flash_header_present(uint32_t vhdr_off)
{
    uint8_t vhdr[BW_VHDR_SIZE];
    if (vhdr_off > BW_FLASH_SIZE ||
        BW_VHDR_SIZE > BW_FLASH_SIZE - vhdr_off)
        return 0;
    if (bw_nand_read(vhdr_off, vhdr, sizeof(vhdr)))
        return 0;
    return vhdr_struct_ok(vhdr);
}