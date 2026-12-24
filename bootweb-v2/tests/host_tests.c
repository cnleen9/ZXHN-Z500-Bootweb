/* Host unit tests for bootweb v2 shared modules (no hardware). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>

#include "bw_board.h"
#include "bw_backup.h"
#include "bw_crc32.h"
#include "bw_layout.h"
#include "bw_sysupgrade.h"
#include "bw_util.h"
#include "bw_zswc.h"

static int failures;
#define CHECK(cond, msg) do { \
    if (!(cond)) { printf("FAIL: %s (%s:%d)\n", msg, __FILE__, __LINE__); failures++; } \
} while (0)

static void test_crc(void)
{
    const char *s = "123456789";
    CHECK(bw_crc32(s, 9) == 0xcbf43926u, "CRC32(123456789)");
    uint32_t c = bw_crc32_update(0, "1234", 4);
    c = bw_crc32_update(c, "56789", 5);
    CHECK(c == 0xcbf43926u, "streaming CRC32");
}

static void test_layout(void)
{
    const struct bw_flash_region *regs;
    unsigned n = 0, i, c;
    CHECK(bw_layout_self_check() == 0, "layout table self-check");
    regs = bw_layout_regions(&n);
    CHECK(regs && n == 17u, "layout region count 17");
    for (i = 0; i < n; i++) {
        uint32_t off = regs[i].offset, len = regs[i].size;
        CHECK(off <= BW_FLASH_SIZE && len <= BW_FLASH_SIZE - off,
              "region inside flash");
        CHECK(((off | len) & (BW_FLASH_BLOCK_SIZE - 1u)) == 0u,
              "region erase-block aligned");
        if (regs[i].flags & BW_REGION_PROTECTED) {
            CHECK(regs[i].write_class == 0u, "protected region class 0");
            for (c = 1; c <= 3; c++)
                CHECK(!bw_layout_write_allowed(off, len,
                                               (enum bw_write_class)c),
                      "protected region never writable");
        } else {
            CHECK((regs[i].flags & BW_REGION_WRITABLE) != 0u &&
                  regs[i].write_class != 0u, "writable region class set");
        }
    }
    CHECK(BW_SLOTC_HDR_OFFSET == BW_SLOTC_OFFSET &&
          BW_SLOTC_HDR_SIZE == 0x800u &&
          BW_SLOTC_PAYLOAD_OFFSET == BW_SLOTC_OFFSET + 0x800u,
          "slot C header/payload offsets");
    CHECK(BW_SLOTC_PAYLOAD_OFFSET + BW_SLOTC_PAYLOAD_MAX == BW_BWMETA_OFFSET &&
          BW_SLOTC_OFFSET + BW_SLOTC_IMAGE_SIZE == BW_BWMETA_OFFSET &&
          BW_BWMETA_OFFSET + BW_BWMETA_SIZE == 0x07f00000u,
          "slot C stops exactly at BWMETA");
    CHECK(bw_layout_write_allowed(0x03400000u, 0x800000u, BW_WRITE_GENERIC),
          "openwrt writable");
    CHECK(bw_layout_write_allowed(0x02000000u, 0x380000u, BW_WRITE_GENERIC),
          "kernel2 writable");
    CHECK(bw_layout_write_allowed(0x01ae0000u, 0x20000u, BW_WRITE_GENERIC),
          "slot1 commit writable");
    CHECK(bw_layout_write_allowed(0x033e0000u, 0x20000u, BW_WRITE_GENERIC),
          "slot2 vhdr writable");
    CHECK(!bw_layout_write_allowed(0x00000000u, 0x20000u, BW_WRITE_GENERIC),
          "mtd1 protected");
    CHECK(!bw_layout_write_allowed(0x00a80000u, 0x20000u, BW_WRITE_GENERIC),
          "slot1 rootfs protected");
    CHECK(!bw_layout_write_allowed(0x03c00000u, 0x20000u, BW_WRITE_GENERIC),
          "rootfs_data protected");
    CHECK(!bw_layout_write_allowed(0x02380000u, 0x20000u, BW_WRITE_GENERIC),
          "slot2 fs copy protected");
    CHECK(!bw_layout_write_allowed(0x07f00000u, 0x20000u, BW_WRITE_GENERIC),
          "slot_b protected");
    CHECK(!bw_layout_write_allowed(0x07e00000u, 0x20000u, BW_WRITE_GENERIC),
          "slot_c_uboot not generically writable");
    CHECK(!bw_layout_write_allowed(0x07e00000u, 0x000c0000u, BW_WRITE_SLOTC),
          "slot_c_uboot never slot_c writable");
    CHECK(bw_layout_write_allowed(0x07ec0000u, 0x00020000u, BW_WRITE_SLOTC),
          "slot_c_bootweb service writable");
    CHECK(!bw_layout_write_allowed(0x07ec0000u, 0x00020001u, BW_WRITE_SLOTC),
          "slot_c_bootweb cannot cross into metadata");
    CHECK(!bw_layout_write_allowed(0x07e00000u, 0x000e0000u, BW_WRITE_SLOTC),
          "slot_c_bootweb cannot overwrite U-Boot A/B");
    CHECK(bw_layout_write_allowed(0x07ee0000u, 0x20000u, BW_WRITE_META),
          "metadata service writable");
    CHECK(!bw_layout_write_allowed(0x07ee0000u, 0x20000u, BW_WRITE_SLOTC),
          "metadata not slot_c class");
    /* Boundary, gap and overflow cases that must never be writable. */
    CHECK(!bw_layout_write_allowed(0x01b00000u, 0x20000u, BW_WRITE_GENERIC),
          "unassigned 5 MiB gap rejected");
    CHECK(!bw_layout_write_allowed(0x03b80000u, 0x100000u, BW_WRITE_GENERIC),
          "span crossing openwrt/rootfs_data rejected");
    CHECK(!bw_layout_write_allowed(0x033e0000u, 0x20200u, BW_WRITE_GENERIC),
          "span crossing slot2_vhdr/openwrt rejected");
    CHECK(!bw_layout_write_allowed(0x03400000u, 0u, BW_WRITE_GENERIC),
          "zero-length write rejected");
    CHECK(!bw_layout_write_allowed(0x03400000u, 0x20000u,
                                   (enum bw_write_class)0),
          "class 0 rejected");
    CHECK(!bw_layout_write_allowed(0x03400000u, 0x20000u,
                                   (enum bw_write_class)99),
          "unknown class rejected");
    CHECK(!bw_layout_write_allowed(0x07ee0000u, 0x20000u, BW_WRITE_GENERIC),
          "metadata not generic class");
    CHECK(!bw_layout_write_allowed(0xfffffff0u, 0x100u, BW_WRITE_GENERIC),
          "uint32 wrap rejected");
    CHECK(!bw_layout_write_allowed(0x08000000u, 1u, BW_WRITE_SLOTC),
          "past flash slot_c rejected");
    CHECK(bw_layout_overlaps_protected(0x07ee0000u, 0x20000u) == 0,
          "metadata not protected");
    CHECK(bw_layout_overlaps_protected(0x00000000u, 0x20000u) == 1,
          "mtd1 overlap protected");
    CHECK(bw_layout_overlaps_protected(0x08000000u, 1u) == 1,
          "past end rejected");
}

static void test_zswc(void)
{
    static uint8_t payload[4096];
    static uint8_t hdr[BW_ZSWC_HDR_SIZE];
    struct bw_zswc_info info;
    unsigned i;
    for (i = 0; i < sizeof(payload); i++)
        payload[i] = (uint8_t)(i * 7u + 3u);
    memset(hdr, 0, sizeof(hdr));
    hdr[0] = 0x5a; hdr[1] = 0x53; hdr[2] = 0x57; hdr[3] = 0x43; /* ZSWC LE */
    hdr[4] = 2;
    uint32_t plen = (uint32_t)sizeof(payload);
    uint32_t pcrc = bw_crc32(payload, sizeof(payload));
    for (i = 0; i < 4; i++) {
        hdr[0x08 + i] = (uint8_t)(plen >> (8 * i));
        hdr[0x0c + i] = (uint8_t)(pcrc >> (8 * i));
        hdr[0x10 + i] = (uint8_t)(0x800u >> (8 * i));
    }
    memcpy(hdr + 0x18, "v2-test", 7);
    memcpy(hdr + 0x28, BW_BOARD_ID, strlen(BW_BOARD_ID));
    uint32_t hcrc = bw_crc32(hdr, sizeof(hdr));
    for (i = 0; i < 4; i++)
        hdr[0x14 + i] = (uint8_t)(hcrc >> (8 * i));

    CHECK(bw_zswc_validate(hdr, BW_SLOTC_PAYLOAD_MAX, 1, &info) == 0,
          "valid ZSWC v2 header");
    CHECK(info.payload_len == sizeof(payload), "zswc payload len");
    CHECK(bw_zswc_check_payload(hdr, payload, sizeof(payload), &info) == 0,
          "valid payload crc");
    payload[0] ^= 1;
    CHECK(bw_zswc_check_payload(hdr, payload, sizeof(payload), &info) == -11,
          "tampered payload rejected");
    payload[0] ^= 1;
    hdr[0x3c] = 1;
    CHECK(bw_zswc_validate(hdr, BW_SLOTC_PAYLOAD_MAX, 1, &info) != 0,
          "non-zero reserved byte rejected for v2");

    /* Legacy ZSWC v1 header: 16 bytes only, rest 0xff, no header CRC. */
    memset(hdr, 0xff, sizeof(hdr));
    hdr[0] = 0x5a; hdr[1] = 0x53; hdr[2] = 0x57; hdr[3] = 0x43;
    hdr[4] = 1; hdr[5] = hdr[6] = hdr[7] = 0;
    for (i = 0; i < 4; i++) {
        hdr[0x08 + i] = (uint8_t)(plen >> (8 * i));
        hdr[0x0c + i] = (uint8_t)(pcrc >> (8 * i));
    }
    CHECK(bw_zswc_validate(hdr, BW_SLOTC_PAYLOAD_MAX, 0, &info) == 0,
          "legacy ZSWC v1 header accepted");
    CHECK(info.format_ver == 1u && info.payload_len == plen,
          "legacy ZSWC v1 fields parsed");
    CHECK(bw_zswc_validate(hdr, BW_SLOTC_PAYLOAD_MAX, 1, &info) == -4,
          "legacy ZSWC v1 rejected when v2 required");
}

static uint8_t *read_file(const char *path, size_t *len)
{
    FILE *f = fopen(path, "rb");
    uint8_t *buf;
    long n;
    if (!f)
        return NULL;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) {
        fclose(f);
        return NULL;
    }
    buf = malloc((size_t)n);
    if (!buf || fread(buf, 1, (size_t)n, f) != (size_t)n) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = (size_t)n;
    return buf;
}

static void test_real_sysupgrade(const char *path)
{
    size_t len = 0;
    uint8_t *buf = read_file(path, &len);
    struct bw_sysupgrade s;
    int rc;
    if (!buf) {
        printf("SKIP: cannot read %s\n", path);
        return;
    }
    rc = bw_sysupgrade_parse(buf, len, &s);
    if (rc) {
        printf("FAIL: real sysupgrade parse rc=%d (%s)\n", rc,
               bw_sysupgrade_strerror(rc));
        failures++;
        free(buf);
        return;
    }
    printf("real sysupgrade: kernel=%u crc=0x%08x root=%u crc=0x%08x vhdr_crc=0x%08x\n",
           s.kernel_len, s.kernel_crc32, s.root_len, s.root_crc32,
           s.vhdr_kernel_crc32);
    CHECK(s.control_len == 20, "CONTROL len 20");
    CHECK(s.kernel_len == 0x380000u, "kernel len 0x380000");
    CHECK(s.root_len <= 0x800000u, "root <= 8 MiB");
    CHECK(s.root_bytes_used == s.root_len, "squashfs bytes_used == root len");
    CHECK(s.vhdr_len == 512, "vhdr len 512");
    CHECK(s.kernel_crc32 == bw_crc32(s.kernel, s.kernel_len), "kernel CRC self-consistent");
    CHECK(s.root_crc32 == bw_crc32(s.root, s.root_len), "root CRC self-consistent");
    CHECK(s.vhdr_kernel_crc32 == bw_crc32(s.kernel + 0x20, 0x37fdccu),
          "vhdr kernel CRC window matches");

    /* Flip one byte inside CONTROL data: tar header checksum is still fine
     * (checksum covers header only), so board check must reject it. */
    {
        /* Locate CONTROL data by scanning for BOARD= in first 4 KiB. */
        size_t i;
        for (i = 512; i + 20 < len && i < 4096; i++) {
            if (memcmp(buf + i, "BOARD=zte_zxhn-z500\n", 20) == 0)
                break;
        }
        if (i + 20 < len && i < 4096) {
            buf[i + 6] = 'X';
            rc = bw_sysupgrade_parse(buf, len, &s);
            CHECK(rc == -12, "tampered CONTROL rejected");
            buf[i + 6] = 'z';
        } else {
            CHECK(0, "could not locate CONTROL data in sample");
        }
    }
    /* Damage vhdr kernel CRC field -> header CRC catch or kernel mismatch. */
    {
        size_t i;
        for (i = 0; i + 512 < len; i++) {
            if (memcmp(buf + i + 0xf4,
                       "\x33\x33\x33\x33\x66\x66\x66\x66\x99\x99\x99\x99\xcc\xcc\xcc\xcc",
                       16) == 0)
                break;
        }
        if (i + 512 < len) {
            buf[i + 0x3c] ^= 0xff;
            rc = bw_sysupgrade_parse(buf, len, &s);
            CHECK(rc == -21, "tampered vendor_header rejected");
        } else {
            CHECK(0, "could not locate vendor_header in sample");
        }
    }
    free(buf);
}

static void test_backup_footer(void)
{
    static uint32_t crcs[BW_FLASH_BLOCK_COUNT];
    static uint8_t footer[BWBAK_FOOTER_SIZE];
    struct bw_backup_part part;
    uint32_t rc = 1, count = 0;
    unsigned i;

    for (i = 0; i < BW_FLASH_BLOCK_COUNT; i++)
        crcs[i] = 0x10000000u + i * 37u;
    CHECK(bw_backup_footer_build(footer, sizeof(footer), crcs,
                                 BW_FLASH_BLOCK_COUNT, 0x12345678u) != 0,
          "footer build returns crc");
    CHECK(bw_backup_footer_validate(footer, sizeof(footer), &count) == 0,
          "footer validates");
    CHECK(count == 17u, "footer region count 17");
    CHECK(bw_le32(footer + 0x18) == 0x12345678u, "footer created_at");
    footer[0x14] ^= 1;
    CHECK(bw_backup_footer_validate(footer, sizeof(footer), &count) != 0,
          "footer corruption rejected");
    footer[0x14] ^= 1;

    CHECK(bw_backup_resolve_part("kernel2", &part) == 0 &&
          part.offset == BW_KERNEL2_OFFSET && part.len == BW_KERNEL2_SIZE,
          "resolve kernel2");
    CHECK(bw_backup_resolve_part("slot1-vhdr.bin", &part) == 0 &&
          part.offset == BW_SLOT1_VHDR_OFFSET && part.len == BW_VHDR_SIZE,
          "resolve slot1-vhdr alias");
    CHECK(bw_backup_resolve_part("slot2_vhdr", &part) == 0 &&
          part.offset == BW_SLOT2_VHDR_OFFSET && part.len == BW_VHDR_SIZE,
          "resolve slot2_vhdr alias");
    CHECK(bw_backup_resolve_part("../mtd1_bootloader", &part) != 0,
          "reject bad part name");
    (void)rc;
}

int main(int argc, char **argv)
{
    test_crc();
    test_layout();
    test_zswc();
    test_backup_footer();
    if (argc > 1)
        test_real_sysupgrade(argv[1]);
    if (failures) {
        printf("HOST_TESTS_FAILED: %d\n", failures);
        return 1;
    }
    printf("HOST_TESTS_OK\n");
    return 0;
}