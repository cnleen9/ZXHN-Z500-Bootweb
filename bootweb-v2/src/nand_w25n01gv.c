/* SPDX-License-Identifier: GPL-2.0-only */
/* Winbond W25N01GV (128 MiB, 2048+64, 128 KiB erase block) over zx-qspi. */
#include "bw_board.h"
#include "bw_crc32.h"
#include "bw_nand.h"
#include "bw_spifc.h"
#include "bw_time.h"
#include "bw_util.h"

#define W25N_WREN        0x06u
#define W25N_PROG_LOAD   0x02u
#define W25N_PROG_EXEC   0x10u
#define W25N_PAGE_READ   0x13u
#define W25N_READ_CACHE  0x03u
#define W25N_READ_CACHE_QUAD 0x6bu
#define W25N_GET_FEATURE 0x0fu
#define W25N_SET_FEATURE 0x1fu
#define W25N_BLOCK_ERASE 0xd8u
#define W25N_READ_ID     0x9fu

#define W25N_SR3_A0      0xa0u
#define W25N_SR3_B0      0xb0u
#define W25N_SR3_C0      0xc0u

#define SR3_BUSY         (1u << 0)
#define SR3_E_FAIL       (1u << 2)
#define SR3_P_FAIL       (1u << 3)
#define SR3_ECC_SHIFT    4u
#define SR3_ECC_MASK     (3u << SR3_ECC_SHIFT)
#define SR3_ECC_UNCORR   (2u << SR3_ECC_SHIFT)

#define OIP_POLLS        2000000u

static uint8_t page_buf[BW_NAND_PAGE_SIZE];
static int quad_reads_ok;

static int feature_get(uint8_t feature, uint8_t *val)
{
    return bw_spifc_op(W25N_GET_FEATURE, feature, 1u, 0u, 1, val, 0, 1u, 0);
}

static int feature_set(uint8_t feature, uint8_t val)
{
    return bw_spifc_op(W25N_SET_FEATURE, feature, 1u, 0u, 2, 0, &val, 1u, 0);
}

static int wait_ready(uint8_t *last_status)
{
    uint32_t i;
    for (i = 0; i < OIP_POLLS; i++) {
        uint8_t st = 0;
        int rc = feature_get(W25N_SR3_C0, &st);
        if (rc)
            return -20 + rc;
        if (!(st & SR3_BUSY)) {
            if (last_status)
                *last_status = st;
            return 0;
        }
    }
    return -21;
}

int bw_nand_init(void)
{
    int rc;
    uint8_t protect = 0;
    uint8_t id[3] = { 0, 0, 0 };

    rc = bw_spifc_init();
    if (rc)
        return -1;
    /* Clear block-protection bits; stock firmware may leave A0 locked.
     * Clearing SR-1 also keeps WP-E=0, so /WP and /HOLD stay available
     * as IO2/IO3 for Quad SPI reads (W25N01GV default). */
    rc = feature_get(W25N_SR3_A0, &protect);
    if (rc)
        return -2;
    if (protect != 0u) {
        rc = feature_set(W25N_SR3_A0, 0u);
        if (rc)
            return -3;
    }
    rc = wait_ready(0);
    if (rc)
        return rc;
    quad_reads_ok = 0;
    rc = bw_spifc_op(W25N_READ_ID, 0u, 0u, 1u, 1, id, 0, 3u, 0);
    if (rc == 0 && id[0] == 0xefu && id[1] == 0xaau && id[2] == 0x21u)
        quad_reads_ok = 1;
    return 0;
}

int bw_nand_read_id(uint8_t id[3])
{
    if (!id)
        return -1;
    /* W25N01GV requires 1 dummy byte after 0x9F (Linux READID_METHOD_OPCODE_DUMMY). */
    return bw_spifc_op(W25N_READ_ID, 0u, 0u, 1u, 1, id, 0, 3u, 0);
}

static int page_read_to_cache(uint32_t page, uint8_t *status_out)
{
    uint8_t st = 0;
    int rc;

    if (page > 0xffffu)
        return -1;
    rc = bw_spifc_op(W25N_PAGE_READ, page, 3u, 0u, 0, 0, 0, 0u, 0);
    if (rc)
        return rc;
    /* W25N01GV tR is ~25 us; delay before the first status poll so we
     * avoid 2-3 extra GET_FEATURE transactions per page. */
    bw_delay_us(20u);
    rc = wait_ready(&st);
    if (rc)
        return rc;
    if (status_out)
        *status_out = st;
    if ((st & SR3_ECC_MASK) == SR3_ECC_UNCORR)
        return -4;
    return 0;
}

static int cache_read(uint32_t col, uint8_t *dst, uint32_t len)
{
    const uint32_t cache_size = BW_NAND_PAGE_SIZE + BW_NAND_OOB_SIZE;
    if (!dst || !len || col > cache_size || len > cache_size - col)
        return -1;
    if (quad_reads_ok)
        return bw_spifc_op(W25N_READ_CACHE_QUAD, col, 2u, 1u, 1, dst, 0, len, 1);
    return bw_spifc_op(W25N_READ_CACHE, col, 2u, 1u, 1, dst, 0, len, 0);
}

int bw_nand_read(uint32_t offset, void *dst, size_t len)
{
    uint8_t *out = (uint8_t *)dst;
    if (!dst || !len || offset > BW_FLASH_SIZE || len > BW_FLASH_SIZE - offset)
        return -1;
    while (len) {
        uint32_t page = offset >> 11;
        uint32_t col = offset & (BW_NAND_PAGE_SIZE - 1u);
        uint32_t chunk = BW_NAND_PAGE_SIZE - col;
        int rc;
        if ((size_t)chunk > len)
            chunk = (uint32_t)len;
        rc = page_read_to_cache(page, 0);
        if (rc)
            return rc;
        rc = cache_read(col, out, chunk);
        if (rc)
            return rc;
        offset += chunk;
        out += chunk;
        len -= chunk;
    }
    return 0;
}

int bw_nand_read_oob(uint32_t block_offset, uint8_t *dst, size_t len)
{
    uint32_t page;
    int rc;
    if (!dst || !len || len > BW_NAND_OOB_SIZE ||
        (block_offset & (BW_FLASH_BLOCK_SIZE - 1u)) != 0u ||
        block_offset > BW_FLASH_SIZE - BW_FLASH_BLOCK_SIZE)
        return -1;
    page = block_offset >> 11;
    rc = page_read_to_cache(page, 0);
    if (rc)
        return rc;
    return cache_read(BW_NAND_PAGE_SIZE, dst, (uint32_t)len);
}

int bw_nand_is_bad(uint32_t block_offset, int *bad)
{
    uint8_t marker[2];
    int rc;
    if (!bad)
        return -1;
    rc = bw_nand_read_oob(block_offset, marker, sizeof(marker));
    if (rc)
        return rc;
    *bad = (marker[0] != 0xffu || marker[1] != 0xffu) ? 1 : 0;
    return 0;
}

static int write_enable(void)
{
    int rc = bw_spifc_op(W25N_WREN, 0u, 0u, 0u, 0, 0, 0, 0u, 0);
    if (rc)
        return rc;
    return 0;
}

int bw_nand_erase_block(uint32_t block_offset)
{
    uint8_t st = 0;
    int bad = 0, rc;

    if ((block_offset & (BW_FLASH_BLOCK_SIZE - 1u)) != 0u ||
        block_offset > BW_FLASH_SIZE - BW_FLASH_BLOCK_SIZE)
        return -1;
    rc = bw_nand_is_bad(block_offset, &bad);
    if (rc)
        return rc;
    if (bad)
        return -2;
    rc = write_enable();
    if (rc)
        return rc;
    rc = bw_spifc_op(W25N_BLOCK_ERASE, block_offset >> 11, 3u, 0u, 0, 0, 0, 0u, 0);
    if (rc)
        return rc;
    rc = wait_ready(&st);
    if (rc)
        return rc;
    if (st & SR3_E_FAIL)
        return -3;
    return 0;
}

int bw_nand_write_page(uint32_t page_offset, const uint8_t *page)
{
    uint8_t st = 0;
    int bad = 0, rc;

    if (!page || (page_offset & (BW_NAND_PAGE_SIZE - 1u)) != 0u ||
        page_offset > BW_FLASH_SIZE - BW_NAND_PAGE_SIZE)
        return -1;
    rc = bw_nand_is_bad(page_offset & ~(BW_FLASH_BLOCK_SIZE - 1u), &bad);
    if (rc)
        return rc;
    if (bad)
        return -2;
    rc = write_enable();
    if (rc)
        return rc;
    rc = bw_spifc_op(W25N_PROG_LOAD, 0u, 2u, 0u, 2, 0, page,
                     BW_NAND_PAGE_SIZE, 0);
    if (rc)
        return rc;
    rc = bw_spifc_op(W25N_PROG_EXEC, page_offset >> 11, 3u, 0u, 0, 0, 0, 0u, 0);
    if (rc)
        return rc;
    rc = wait_ready(&st);
    if (rc)
        return rc;
    if (st & SR3_P_FAIL)
        return -4;
    if (st & SR3_E_FAIL)
        return -5;
    return 0;
}

int bw_nand_write(uint32_t offset, const void *src, size_t len)
{
    const uint8_t *in = (const uint8_t *)src;
    if (!src || !len || (offset & (BW_NAND_PAGE_SIZE - 1u)) != 0u ||
        (len & (BW_NAND_PAGE_SIZE - 1u)) != 0u ||
        offset > BW_FLASH_SIZE || len > BW_FLASH_SIZE - offset)
        return -1;
    while (len) {
        int rc = bw_nand_write_page(offset, in);
        if (rc)
            return rc;
        offset += BW_NAND_PAGE_SIZE;
        in += BW_NAND_PAGE_SIZE;
        len -= BW_NAND_PAGE_SIZE;
    }
    return 0;
}

int bw_nand_read_crc(uint32_t offset, uint32_t len, uint32_t *crc_out)
{
    uint32_t crc = 0;
    if (!crc_out || offset > BW_FLASH_SIZE || len > BW_FLASH_SIZE - offset)
        return -1;
    while (len) {
        uint32_t chunk = len > BW_NAND_PAGE_SIZE ? BW_NAND_PAGE_SIZE : len;
        int rc = bw_nand_read(offset, page_buf, chunk);
        if (rc)
            return rc;
        crc = bw_crc32_update(crc, page_buf, chunk);
        offset += chunk;
        len -= chunk;
    }
    *crc_out = crc;
    return 0;
}