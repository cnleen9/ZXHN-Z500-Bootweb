/* SPDX-License-Identifier: GPL-2.0-only */
/* Bootweb v2 early entry: UART + native SPI-NAND bring-up, slot inspection.
 * Stage B RAM test image: writes are compiled out by BW_WRITE_DISABLED. */
#include "bw_board.h"
#include "bw_crc32.h"
#include "bw_console.h"
#include "bw_eth.h"
#include "bw_layout.h"
#include "bw_led.h"
#include "bw_meta.h"
#include "bw_nand.h"
#include "bw_net.h"
#include "bw_time.h"
#include "bw_sysupgrade.h"
#include "bw_spifc.h"
#include "bw_util.h"
#include "bw_zswc.h"

static void spifc_debug(const char *tag)
{
    bw_printf("  spifc[%s] ver=%x en=%x c0=%x c1=%x c2=%x tim=%x sw=%x raw=%x\n",
              tag,
              bw_spifc_read_reg(0x00), bw_spifc_read_reg(0x08),
              bw_spifc_read_reg(0x0c), bw_spifc_read_reg(0x10),
              bw_spifc_read_reg(0x14), bw_spifc_read_reg(0x24),
              bw_spifc_read_reg(0x34), bw_spifc_read_reg(0x2c));
}

static void print_hex_bytes(const char *tag, const uint8_t *p, int n)
{
    int i;
    bw_printf("  %s:", tag);
    for (i = 0; i < n; i++)
        bw_printf(" %02x", p[i]);
    bw_putc('\n');
}

/* ZX279128S SoC software reset: topcrm @ 0x94000000, syscon-reboot
 * offset 0x44, mask/value bit 0 (same as Linux DTS reboot node). */
#define TOPCRM_BASE        0x94000000u
#define TOPCRM_REBOOT_REG  0x44u

void bw_board_reboot(void)
{
    volatile uint32_t *p = (volatile uint32_t *)(uintptr_t)(TOPCRM_BASE + TOPCRM_REBOOT_REG);
    uint32_t i;

    bw_puts("reboot: triggering ZX279128S topcrm reset...\n");
    *p = *p | 1u;
    /* Give the SoC a moment to reset; if it does not, park instead of
     * falling back into the shell with an unknown hardware state. */
    for (i = 0; i < 5000000u; i++)
        __asm__ volatile("nop" ::: "memory");
    bw_puts("reboot: reset did not fire, halting\n");
    for (;;)
        __asm__ volatile("wfi" ::: "memory");
}

static void do_reboot(void)
{
    bw_board_reboot();
}

static int parse_hex(const char *s, const char **end, uint32_t *out)
{
    uint32_t v = 0;
    int digits = 0;
    while (*s == ' ')
        s++;
    if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
        s += 2;
    for (;;) {
        char c = *s;
        uint32_t d;
        if (c >= '0' && c <= '9')
            d = (uint32_t)(c - '0');
        else if (c >= 'a' && c <= 'f')
            d = (uint32_t)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F')
            d = (uint32_t)(c - 'A' + 10);
        else
            break;
        v = (v << 4) | d;
        digits++;
        s++;
    }
    if (!digits)
        return 0;
    if (end)
        *end = s;
    *out = v;
    return 1;
}

static void cmd_mr(const char *args)
{
    uint32_t addr = 0, val = 0;
    const char *p = args;
    volatile uint32_t *ptr;

    if (!parse_hex(p, &p, &addr)) {
        bw_puts("usage: mr <hex_addr> [hex_val]\n");
        return;
    }
    ptr = (volatile uint32_t *)(uintptr_t)addr;
    if (parse_hex(p, &p, &val)) {
        *ptr = val;
        __asm__ volatile("dsb sy" ::: "memory");
        bw_printf("%08x <- %08x (readback %08x)\n", addr, val, *ptr);
    } else {
        bw_printf("%08x = %08x\n", addr, *ptr);
    }
}

static void cmd_read(const char *args)
{
    static uint8_t buf[256];
    uint32_t off = 0, len = 0x40u, i;
    const char *p = args;
    int rc;

    if (!parse_hex(p, &p, &off)) {
        bw_puts("usage: read <hex_offset> [hex_len<=100]\n");
        return;
    }
    if (parse_hex(p, &p, &len)) {
        if (len > sizeof(buf)) {
            bw_puts("len too large (max 0x100)\n");
            return;
        }
    } else {
        len = 0x40u;
    }
    if (!len) {
        bw_puts("len must be > 0\n");
        return;
    }
    if (off > BW_FLASH_SIZE || len > BW_FLASH_SIZE - off) {
        bw_puts("range out of flash\n");
        return;
    }
    rc = bw_nand_read(off, buf, len);
    if (rc) {
        bw_printf("read failed rc=%d\n", rc);
        return;
    }
    for (i = 0; i < len; i += 16u) {
        uint32_t j;
        bw_printf("%08x:", off + i);
        for (j = 0; j < 16u; j++) {
            if (i + j < len)
                bw_printf(" %02x", buf[i + j]);
            else
                bw_puts("   ");
        }
        bw_puts("  ");
        for (j = 0; j < 16u && i + j < len; j++) {
            uint8_t c = buf[i + j];
            bw_putc((c >= 0x20u && c < 0x7fu) ? (char)c : '.');
        }
        bw_putc('\n');
    }
}

static void cmd_bench(void)
{
    static uint8_t buf[16384];
    uint64_t t0, t1;
    uint32_t i, crc = 0;
    int rc = 0;

    t0 = bw_time_ms();
    for (i = 0; i < 64u; i++) {
        rc = bw_nand_read(0x00a80000u + i * (uint32_t)sizeof(buf), buf, sizeof(buf));
        if (rc)
            break;
    }
    t1 = bw_time_ms();
    bw_printf("bench nand_read 1MiB: %u ms rc=%d\n",
              (unsigned)(t1 - t0), rc);

    t0 = bw_time_ms();
    for (i = 0; i < 512u; i++)
        rc = bw_spifc_op(0x03, 0, 2, 1, 1, buf, 0, 2048u, 0);
    t1 = bw_time_ms();
    bw_printf("bench cache_read 1MiB: %u ms rc=%d\n",
              (unsigned)(t1 - t0), rc);

    t0 = bw_time_ms();
    for (i = 0; i < 512u; i++) {
        uint8_t st = 1;
        rc = bw_spifc_op(0x13, i & 0x3ffu, 3, 0, 0, 0, 0, 0, 0);
        while (rc == 0 && (st & 1u))
            rc = bw_spifc_op(0x0f, 0xc0, 1, 0, 1, &st, 0, 1, 0);
    }
    t1 = bw_time_ms();
    bw_printf("bench page_load 512p: %u ms rc=%d\n",
              (unsigned)(t1 - t0), rc);

    t0 = bw_time_ms();
    for (i = 0; i < 64u; i++)
        crc = bw_crc32_update(crc, buf, sizeof(buf));
    t1 = bw_time_ms();
    bw_printf("bench crc32 1MiB: %u ms crc=%08x\n",
              (unsigned)(t1 - t0), crc);

    {
        static uint8_t ref[2048];
        static uint8_t quad[2048];
        uint32_t diff = 0xffffffffu;
        int qrc;
        rc = bw_nand_read(0x00a80000u, ref, 2048u);
        for (i = 0; i < 2048u; i++)
            quad[i] = 0xa5u;
        qrc = bw_spifc_op(0x6b, 0, 2, 1, 1, quad, 0, 2048u, 1);
        for (i = 0; i < 2048u; i++) {
            if (ref[i] != quad[i]) {
                diff = i;
                break;
            }
        }
        bw_printf("bench quad 1page: rc=%d diff=%u ref0=%02x q0=%02x\n",
                  qrc, diff, ref[0], quad[0]);
        {
            uint32_t odiff = 0xffffffffu;
            rc = bw_spifc_op(0x03, 2048u, 2, 1, 1, ref, 0, 64u, 0);
            qrc = bw_spifc_op(0x6b, 2048u, 2, 1, 1, quad, 0, 64u, 1);
            for (i = 0; i < 64u; i++) {
                if (ref[i] != quad[i]) {
                    odiff = i;
                    break;
                }
            }
            bw_printf("bench quad oob64: rc=%d diff=%u s0=%02x q0=%02x\n",
                      qrc, odiff, ref[0], quad[0]);
        }
        if (!qrc && diff == 0xffffffffu) {
            t0 = bw_time_ms();
            for (i = 0; i < 512u; i++)
                qrc = bw_spifc_op(0x6b, 0, 2, 1, 1, buf, 0, 2048u, 1);
            t1 = bw_time_ms();
            bw_printf("bench quad_read 1MiB: %u ms rc=%d\n",
                      (unsigned)(t1 - t0), qrc);
        }
    }
}

static char shell_line[96];
static int shell_len;

static void shell_poll(void)
{
    int c = bw_getc_nonblock();
    if (c < 0)
        return;
    if (c == '\r' || c == '\n') {
        shell_line[shell_len] = 0;
        bw_putc('\n');
        if (shell_len > 0) {
            if (bw_strcmp(shell_line, "reboot") == 0 || bw_strcmp(shell_line, "r") == 0) {
                do_reboot();
            } else if (bw_strcmp(shell_line, "help") == 0 || bw_strcmp(shell_line, "?") == 0) {
                bw_puts("help                         list commands\n");
                bw_puts("reboot | r                   reset SoC via topcrm 0x94000044\n");
                bw_puts("read <hex_off> [hex_len]     hexdump NAND (len <= 0x100)\n");
                bw_puts("net                          print link and ethernet counters\n");
                bw_puts("mr <hex_addr> [hex_val]      read/write a 32-bit register\n");
                bw_puts("bench                        time 1MiB NAND/CRC paths\n");
            } else if (bw_strcmp(shell_line, "bench") == 0) {
                cmd_bench();
            } else if (bw_strcmp(shell_line, "net") == 0 || bw_strcmp(shell_line, "link") == 0) {
                bw_eth_stats();
                bw_eth_debug();
                bw_net_print_ip();
            } else if (bw_strncmp(shell_line, "mr ", 3) == 0) {
                cmd_mr(shell_line + 3);
            } else if (bw_strncmp(shell_line, "read ", 5) == 0) {
                cmd_read(shell_line + 5);
            } else {
                bw_printf("unknown command: %s\n", shell_line);
            }
        }
        shell_len = 0;
        bw_puts("bootweb> ");
    } else if (c == 0x7f || c == 0x08) {
        if (shell_len > 0) {
            shell_len--;
            bw_puts("\b \b");
        }
    } else if (c >= 0x20 && c < 0x7f && shell_len < (int)sizeof(shell_line) - 1) {
        shell_line[shell_len++] = (char)c;
        bw_putc((char)c);
    }
}

static uint8_t vhdr_buf[BW_VHDR_SIZE] __attribute__((aligned(4)));
static uint8_t slotc_hdr[BW_ZSWC_HDR_SIZE] __attribute__((aligned(4)));

static void print_vhdr_summary(const char *name, uint32_t offset)
{
    int rc;
    uint32_t kcrc, hcrc1, hcrc2;

    rc = bw_nand_read(offset, vhdr_buf, sizeof(vhdr_buf));
    if (rc) {
        bw_printf("  %s read failed rc=%d\n", name, rc);
        return;
    }
    kcrc = bw_le32(vhdr_buf + BW_VHDR_KERNEL_CRC_OFS);
    print_hex_bytes(name, vhdr_buf, 16);
    hcrc1 = bw_le32(vhdr_buf + BW_VHDR_HDR_CRC1_OFS);
    hcrc2 = bw_le32(vhdr_buf + BW_VHDR_HDR_CRC2_OFS);
    bw_printf("  %s@0x%x kernel_crc=0x%x hdr_crc1=0x%x(crc %s) hdr_crc2=0x%x(crc %s)\n",
              name, offset, kcrc, hcrc1,
              bw_crc32(vhdr_buf, BW_VHDR_HDR_CRC1_OFS) == hcrc1 ? "ok" : "BAD",
              hcrc2,
              bw_crc32(vhdr_buf, BW_VHDR_HDR_CRC2_OFS) == hcrc2 ? "ok" : "BAD");
}

static void print_slotc_summary(void)
{
    struct bw_zswc_info info;
    uint32_t hcrc, stored;
    int rc = bw_nand_read(BW_SLOTC_HDR_OFFSET, slotc_hdr, sizeof(slotc_hdr));
    if (rc) {
        bw_printf("  slot C header read failed rc=%d\n", rc);
        return;
    }
    /* Decode raw ZSWC header fields before validation for diagnostics. */
    hcrc = bw_crc32_update(0, slotc_hdr, 0x14);
    {
        static const uint8_t zero4[4] = {0, 0, 0, 0};
        hcrc = bw_crc32_update(hcrc, zero4, 4);
    }
    hcrc = bw_crc32_update(hcrc, slotc_hdr + 0x18, BW_ZSWC_HDR_SIZE - 0x18);
    stored = bw_le32(slotc_hdr + 0x14);
    print_hex_bytes("slot C raw0", slotc_hdr, 32);
    bw_printf("  slot C fields: magic=0x%x ver=%u paylen=0x%x paycrc=0x%x hdrlen=0x%x hcrc=0x%x calc=0x%x\n",
              bw_le32(slotc_hdr + 0x00), bw_le32(slotc_hdr + 0x04),
              bw_le32(slotc_hdr + 0x08), bw_le32(slotc_hdr + 0x0c),
              bw_le32(slotc_hdr + 0x10), stored, hcrc);
    print_hex_bytes("slot C build", slotc_hdr + 0x18, 16);
    print_hex_bytes("slot C board", slotc_hdr + 0x28, 16);
    rc = bw_zswc_validate(slotc_hdr, BW_SLOTC_PAYLOAD_MAX, 0, &info);
    if (rc) {
        bw_printf("  slot C header: absent/invalid (zswc rc=%d)\n", rc);
        return;
    }
    if (info.format_ver == 1u) {
        bw_printf("  slot C: ZSWC v1 legacy len=0x%x crc=0x%x\n",
                  info.payload_len, info.payload_crc32);
        return;
    }
    bw_printf("  slot C: ZSWC v%u len=0x%x crc=0x%x build=%s board=%s\n",
              info.format_ver, info.payload_len, info.payload_crc32,
              info.build_id, info.board_id);
}

void bws_start(void)
{
    static const uint8_t mac[6] = {0x02, 0x5a, 0x00, 0x00, 0x0b, 0x01};
    uint8_t id[3] = {0, 0, 0};
    int rc;

    bw_gt_init();
    bw_led_init();
    bw_led_blink_start();
    bw_puts("\n\n[bootweb-v2] ZX279128S / ZXHN Z500\n");
    bw_printf("[bootweb-v2] build=%s board=%s link=0x%x\n",
              BW_BUILD_ID, BW_BOARD_ID, BW_RAM_CODE_BASE);
    bw_puts("[bootweb-v2] native zx-qspi + W25N01GV, UART011 console\n");

    rc = bw_nand_init();
    bw_printf("[bootweb-v2] nand init rc=%d\n", rc);
    spifc_debug("after init");
    if (!rc) {
        rc = bw_nand_read_id(id);
        if (rc)
            bw_printf("[bootweb-v2] jedec id read rc=%d\n", rc);
        else {
            bw_printf("[bootweb-v2] jedec id %02x %02x %02x\n",
                      id[0], id[1], id[2]);
            spifc_debug("after id");
        }
        {
            uint8_t sr = 0;
            int wrc = bw_spifc_op(0x0f, 0xc0, 1, 0, 1, &sr, 0, 1, 0);
            bw_printf("[bootweb-v2] raw GET_FEATURE C0 rc=%d val=%02x\n", wrc, sr);
            spifc_debug("after feature");
        }
    }

    if (!rc) {
        bw_puts("[bootweb-v2] slot headers:\n");
        print_vhdr_summary("slot1_vhdr", 0x01ae0000u);
        print_vhdr_summary("slot2_vhdr", 0x033e0000u);
        print_slotc_summary();
    }

#ifndef BW_WRITE_DISABLED
    bw_printf("[bootweb-v2] layout self-check rc=%d (17 regions)\n",
              bw_layout_self_check());
    {
        const struct bw_meta *m;
        int mrc = bw_meta_init();
        m = bw_meta_get();
        bw_printf("[bootweb-v2] meta init rc=%d seq=%u idx=%u slot1_vhdr=%s\n",
                  mrc, (unsigned)m->seq, (unsigned)bw_meta_slot_index(),
                  m->slot1_vhdr_valid ? "backed-up" : "missing");
    }
    bw_puts("[bootweb-v2] write services enabled (whitelist regions only)\n");
#else
    bw_puts("[bootweb-v2] WRITE_DISABLED build (RAM read-only test)\n");
#endif
    bw_puts("[bootweb-v2] network init: native GMAC + lwIP + HTTP\n");
    {
        int net_ok = 0;
        if (bw_eth_init(mac) == 0) {
            if (bw_net_init(mac) == 0) {
                bw_puts("[net] DHCP client + HTTP server on port 80 started\n");
                net_ok = 1;
            } else {
                bw_puts("[net] lwIP init failed\n");
            }
        } else {
            bw_puts("[net] ethernet init failed\n");
        }
        if (net_ok)
            bw_led_boot_ok();
    }
    bw_puts("[bootweb-v2] running; entering command shell\n");
    bw_puts("\n[bootweb-v2] command shell: help | reboot | read <hex_off> [hex_len] | net | mr <addr> [val]\n");
    bw_puts("bootweb> ");
    for (;;) {
        bw_led_poll();
        bw_net_poll();
        shell_poll();
    }
}