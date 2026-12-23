/* SPDX-License-Identifier: GPL-2.0-only */
/* ZWRT chain-load shim for ZX279128S (ZTE Z500) - P2 minimal
 *
 * SPL behaviour on this SoC (docs/26): it copies the ZTE header's payload
 * (flash 0x20800, hdr[0x14] bytes -> here 0x50000) verbatim to 0x47F00000,
 * then jumps there. No signature, no fallback: whatever sits at 0x20800 is
 * the only stage 2.
 *
 * This shim sits at 0x47F00000 in the real (flash) build. It:
 *   1. prints a banner over the ZTE UART (polled, no init needed),
 *   2. reads the ORIGINAL stage-2 payload from slot B (flash 0x7F00800 =
 *      header 0x7F00000 + 0x800, 0x50000 bytes) into RAM at 0x44000000
 *      using its own SPIFC register sequence (hard-coded config/mode values
 *      from docs/34 - no U-Boot command table). Slot B holds a verbatim
 *      copy of the stock mtd1 0x20000..0x707FF slice (header + payload) and
 *      sits at the top 1 MiB of the flash (0x7F00000..0x7FFFFFF): mtd1's
 *      tail is NOT usable (0x80000..0xBFFFF is only 256 KiB, 0xC0000..0xDFFFF
 *      is the env block U-Boot rewrites on every boot), so the copy lives
 *      outside every DTS partition (rootfs_data should be trimmed to end at
 *      0x7F00000 when it is brought into use),
 *   3. CRC32-checks the read against the expected value 0x5523f32e,
 *   4. copies a tiny position-independent trampoline to 0x43F00000,
 *   5. calls it: copy 0x44000000 -> dst, then branch to entry (real build:
 *      dst = entry = 0x47F00000, i.e. the original U-Boot resumes exactly as
 *      if SPL had loaded it).
 *
 * RAM_TEST build (linked at 0x43000000, run from U-Boot `go 0x43000000`):
 * dst is 0x47000000 instead of 0x47F00000 (0x47F00000 holds live U-Boot
 * during `go`), entry is a marker function that prints and returns, and the
 * entry stub saves/restores U-Boot's sp/lr so control returns cleanly.
 *
 * Zero flash writes. The same SPIFC read + trampoline code is exercised in
 * both builds; only the destination/entry addresses differ.
 */
#include <stdint.h>
#include <stddef.h>

#ifndef RAM_TEST
/* ---- real build ---- */
#define LINK_ENTRY_ADDR  0x47F00000u
#define SLOT_C_DST       0x43000000u   /* bootweb link address */
#define SLOT_C_ENTRY     0x43000000u
#define SLOT_B_DST       0x47F00000u   /* stock U-Boot / stage2 address */
#define SLOT_B_ENTRY     0x47F00000u
#else
/* ---- RAM test build ---- */
#define LINK_ENTRY_ADDR  0x43000000u
#define COPY_DST         0x47000000u
#endif

#define STACK_TOP        0x44FF0000u
#define TEMP_BASE        0x44000000u
#define TRAMP_ADDR       0x43F00000u

/* Reset button: GPIO0 line 6, active low (0 = pressed). */
#define LSP0_CRM_BASE    0x94400000u
#define LSP0_GPIO_CLK    0x1cu
#define GPIO0_BASE       0x94407000u
#define GPIO_DATA        0x14u
#define RESET_BIT        6u

/* Slot B: verbatim copy of stock mtd1 0x20000..0x707FF stored at flash
 * 0x7F00000 (top 1 MiB, reserved). Payload starts 0x800 past its header,
 * same layout as slot A. */
#define STAGE2_SRC       0x7F00800u
#define STAGE2_LEN       0x50000u
#define STAGE2_CRC_EXP   0x5523f32eu

/* Slot C (P3): preferred custom-U-Boot slot at flash 0x7E00000 (1 MiB,
 * reserved below slot B). Layout:
 *   +0x000 0x800-byte header page:
 *           0x00 magic   0x4357535A ("ZSWC" in flash byte order)
 *           0x04 version 1
 *           0x08 length  payload length in bytes (multiple of 4,
 *                        1..0x50000)
 *           0x0C crc32   IEEE CRC32 of the payload
 *           rest 0xFF
 *   +0x800 payload (copied to 0x47F00000 and entered there, exactly like
 *          the stock stage2). If the header is erased (FF), magic is wrong,
 *          length is out of range, or the CRC does not match, the shim
 *          falls back to slot B (stock stage2).
 */
#define SLOT_C_HDR       0x7E00000u
#define SLOT_C_PAYLOAD   0x7E00800u
#define SLOT_C_MAX       0xDF800u
#define SLOT_C_MAGIC     0x4357535Au
#define SLOT_C_VERSION   1u
#define SLOT_C_VERSION2  2u
#define HDR_BUF          0x43E00000u   /* 0x800 bytes, below trampoline area */

struct slotc_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t length;
    uint32_t crc32;
    uint32_t header_len;
    uint32_t header_crc;
    uint8_t  build_id[16];
    uint8_t  board_id[16];
    uint32_t flags;
};

/* ---------------- UART (ZTE UART011: DR +0x04, FR +0x14, TXFF bit5) ------ */
#define UART_BASE 0x94404000u
static inline void putc_(char c)
{
    while (*(volatile uint32_t *)(UART_BASE + 0x14u) & 0x20u)
        ;
    *(volatile uint32_t *)(UART_BASE + 0x04u) = (uint32_t)(uint8_t)c;
}
static void puts_(const char *s) { while (*s) putc_(*s++); }
static void puthex_(uint32_t v)
{
    int i;
    puts_("0x");
    for (i = 28; i >= 0; i -= 4) {
        uint32_t d = (v >> i) & 0xfu;
        putc_(d < 10u ? (char)('0' + d) : (char)('a' + d - 10u));
    }
}

/* ---------------- SPIFC direct register driver (read only) ---------------- */
#define SPIFC_BASE 0x94406000u
#define SREG(o) (*(volatile uint32_t *)(SPIFC_BASE + (o)))
#define R_TRIGGER 0x04u
#define R_STATUS  0x08u
#define R_CONTROL 0x0cu
#define R_CONFIG  0x10u
#define R_MODE    0x14u
#define R_LENGTH  0x18u
#define R_ADDRESS 0x1cu
#define R_OPCODE  0x20u
#define R_DONE    0x2cu
#define R_TIMEOUT 0x30u
#define R_FIFO    0x34u
#define R_DATA    0x38u

#define WAIT_POLLS 2000000u
#define OIP_POLLS  10000u

/* Command descriptors (hard-coded from docs/34 table, zx_spifc_assemble):
 *   opcode / config(+0x10) / mode(+0x14)
 *   cmd18 PAGE READ      : 0x13 / 0x10 / 0x0040   (addr = page number)
 *   cmd20 READ CACHE x4  : 0x3b / 0x16 / 0x1024   (addr = column, mode|4)
 *   cmd22 GET FEATURE    : 0x0f / 0x12 / 0x0000   (addr = feature reg)      */
#define CMD_PAGE_READ_OP   0x13u
#define CMD_PAGE_READ_CFG  0x10u
#define CMD_PAGE_READ_MODE 0x0040u
#define CMD_READ_CACHE_OP  0x3bu
#define CMD_READ_CACHE_CFG 0x16u
#define CMD_READ_CACHE_MODE 0x1024u
#define CMD_GET_FEAT_OP    0x0fu
#define CMD_GET_FEAT_CFG   0x12u
#define CMD_GET_FEAT_MODE  0x0000u

static void spifc_begin(void)
{
    uint32_t v = SREG(R_STATUS);
    if ((v & 2u) == 0u) {
        v = SREG(R_STATUS);
        SREG(R_STATUS) = v | 1u;
    }
}
static void spifc_arm(uint32_t op, uint32_t cfg, uint32_t mode,
                      uint32_t addr, uint32_t len)
{
    SREG(R_MODE) = mode;
    SREG(R_LENGTH) = len ? len - 1u : 0u;
    SREG(R_ADDRESS) = addr;
    SREG(R_OPCODE) = op;
    SREG(R_CONFIG) = cfg;
    SREG(R_CONTROL) |= 0x1c440u;
    (void)SREG(R_DONE);
    SREG(R_TIMEOUT) = 0x3fu;
    SREG(R_TRIGGER) |= 1u;
}
static int spifc_wait_done(void)
{
    uint32_t i;
    for (i = 0; i < WAIT_POLLS; i++)
        if (SREG(R_DONE) & 1u)
            return 0;
    return -1;
}
static int spifc_drain(uint8_t *dst, uint32_t len)
{
    uint32_t words = len >> 2, rem = len & 3u, i;
    for (i = 0; i < words; i++) {
        uint32_t polls = 0, w;
        while ((SREG(R_FIFO) & 0x1f00u) == 0u)
            if (++polls > WAIT_POLLS) return -1;
        w = SREG(R_DATA);
        dst[(i << 2) + 0u] = (uint8_t)w;
        dst[(i << 2) + 1u] = (uint8_t)(w >> 8);
        dst[(i << 2) + 2u] = (uint8_t)(w >> 16);
        dst[(i << 2) + 3u] = (uint8_t)(w >> 24);
    }
    if (rem) {
        uint32_t polls = 0, w;
        while ((SREG(R_FIFO) & 0x1f00u) == 0u)
            if (++polls > WAIT_POLLS) return -1;
        w = SREG(R_DATA);
        for (i = 0; i < rem; i++)
            dst[(words << 2) + i] = (uint8_t)(w >> (i << 3));
    }
    return 0;
}
static int spifc_get_feature(uint32_t feature, uint32_t *out)
{
    uint8_t b = 0;
    spifc_begin();
    spifc_arm(CMD_GET_FEAT_OP, CMD_GET_FEAT_CFG, CMD_GET_FEAT_MODE, feature, 1u);
    if (spifc_wait_done()) return -1;
    if (spifc_drain(&b, 1u)) return -1;
    *out = b;
    return 0;
}
/* Read `len` bytes (<=2048) at page `page`, column `col` from the NAND cache. */
static int spifc_read_cache(uint32_t page, uint32_t col, uint8_t *dst, uint32_t len)
{
    uint32_t spin, st;
    spifc_begin();
    spifc_arm(CMD_PAGE_READ_OP, CMD_PAGE_READ_CFG, CMD_PAGE_READ_MODE, page, 0u);
    if (spifc_wait_done()) return -1;
    st = 1u;
    for (spin = 0; spin < OIP_POLLS; spin++) {
        if (spifc_get_feature(0xc0u, &st)) return -2;
        if ((st & 1u) == 0u) break;
    }
    if (spin == OIP_POLLS) return -3;
    spifc_begin();
    spifc_arm(CMD_READ_CACHE_OP, CMD_READ_CACHE_CFG, CMD_READ_CACHE_MODE, col, len);
    if (spifc_drain(dst, len)) return -4;
    if (spifc_wait_done()) return -5;
    return 0;
}
static int flash_read_page(uint32_t flash_off, uint8_t *dst, uint32_t len)
{
    return spifc_read_cache(flash_off >> 11, flash_off & 0x7ffu, dst, len);
}

/* ---------------- CRC32 (IEEE, bitwise) --------------------------------- */
static uint32_t crc32_calc(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xffffffffu;
    while (n--) {
        int k;
        c ^= *p++;
        for (k = 0; k < 8; k++)
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
    }
    return c ^ 0xffffffffu;
}

/* ---------------- position-independent trampoline ------------------------
 * void tramp(uint32_t src, uint32_t dst, uint32_t len, uint32_t entry)
 * r0=src, r1=dst, r2=len, r3=entry. Copies len bytes (multiple of 4) src->dst,
 * syncs, invalidates I-cache, clears r0-r2, and tail-branches to entry.
 * No literal pools, no absolute addresses: the whole body can be memcpy'd to
 * another address and called there (it overwrites the shim in the real build). */
__attribute__((naked, noinline, used, section(".text.tramp")))
static void trampoline(uint32_t src, uint32_t dst, uint32_t len, uint32_t entry)
{
    __asm__ volatile(
        "mov  r12, r3\n\t"
        "1:\n\t"
        "cmp  r2, #0\n\t"
        "beq  2f\n\t"
        "ldr  r3, [r0], #4\n\t"
        "str  r3, [r1], #4\n\t"
        "subs r2, r2, #4\n\t"
        "bne  1b\n\t"
        "2:\n\t"
        "dsb\n\t"
        "isb\n\t"
        "mov  r0, #0\n\t"
        "mcr  p15, 0, r0, c7, c5, 0\n\t"   /* ICIALLU */
        "dsb\n\t"
        "isb\n\t"
        "mov  r1, #0\n\t"
        "mov  r2, #0\n\t"
        "bx   r12\n\t"
        ".globl shim_tramp_end\n\t"
        "shim_tramp_end:\n\t"
        ::: "memory");
}
extern char shim_tramp_end[];

#ifdef RAM_TEST
/* marker the trampoline tail-branches to in the RAM test */
static void marker(void)
{
    puts_("[shim] trampoline landed at marker: JUMP OK\n");
}
#endif

static void copy_bytes(uint8_t *d, const uint8_t *s, uint32_t n)
{
    while (n--) *d++ = *s++;
}

static void delay_loops(uint32_t n)
{
    volatile uint32_t i;
    for (i = 0; i < n; i++)
        __asm__ volatile("nop");
}

/* Sample the reset key at early boot; low (bit6 == 0) means held. */
static int reset_button_pressed(void)
{
    uint32_t clk = *(volatile uint32_t *)(uintptr_t)(LSP0_CRM_BASE + LSP0_GPIO_CLK);
    int low = 0, i;
    if ((clk & 1u) == 0u) {
        *(volatile uint32_t *)(uintptr_t)(LSP0_CRM_BASE + LSP0_GPIO_CLK) = clk | 1u;
        delay_loops(20000u);
    }
    puts_("[shim] reset GPIO0 bit6:");
    for (i = 0; i < 5; i++) {
        uint32_t data = *(volatile uint32_t *)(uintptr_t)(GPIO0_BASE + GPIO_DATA);
        int bit = (int)((data >> RESET_BIT) & 1u);
        putc_(' ');
        putc_(bit ? '1' : '0');
        if (!bit)
            low++;
        if (i < 4)
            delay_loops(600000u);
    }
    puts_(low >= 4 ? " -> RESET PRESSED\n" : " -> reset released\n");
    return low >= 4;
}

/* Poll the UART RX FIFO for a short window: 'b' selects slot C bootweb.
 * The host serial monitor can send this automatically after the prompt. */
static int serial_bootweb_key(void)
{
    uint32_t i;
    /* Early boot runs at a low clock: 4 x 600000 delay loops take about
     * two seconds (measured on Z500).  Keep the same ~2 s window here. */
    for (i = 0; i < 60u; i++) {
        uint32_t fr = *(volatile uint32_t *)(UART_BASE + 0x14u);
        if ((fr & 0x10u) == 0u) { /* RXFE clear: data available */
            uint32_t c = *(volatile uint32_t *)(UART_BASE + 0x04u) & 0xffu;
            if (c == 'b' || c == 'B')
                return 1;
        }
        delay_loops(40000u);
    }
    return 0;
}

int shim_main(void)
{
    uint32_t page, crc, len, i;
    int rc = 0;
    int chosen = 0;            /* 0 = none, 1 = slot C, 2 = slot B */
    uint32_t chosen_len = 0, chosen_data_len = 0, chosen_crc = 0;
#ifndef RAM_TEST
    uint32_t chosen_dst = SLOT_B_DST, chosen_entry = SLOT_B_ENTRY;
#endif
    int reset_pressed;
    int serial_key = 0;
    const uint32_t tlen = (uint32_t)(shim_tramp_end - (char *)&trampoline);
    typedef void (*tramp_fn)(uint32_t, uint32_t, uint32_t, uint32_t);
    const volatile struct slotc_hdr *h = (const volatile struct slotc_hdr *)(uintptr_t)HDR_BUF;
    uint32_t hm, hv, hl, hc;

    puts_("\n[shim] ZWRT chain-load shim (P3 v2 slot-C selector) ");
#ifdef RAM_TEST
    puts_("RAM-TEST build at "); puthex_(LINK_ENTRY_ADDR); puts_("\n");
#else
    puts_("FLASH build at "); puthex_(LINK_ENTRY_ADDR); puts_("\n");
#endif
    puts_("  slotC hdr="); puthex_(SLOT_C_HDR);
    puts_(" payload="); puthex_(SLOT_C_PAYLOAD);
    puts_(" max="); puthex_(SLOT_C_MAX);
    puts_("\n  slotB src="); puthex_(STAGE2_SRC);
    puts_(" len="); puthex_(STAGE2_LEN);
    puts_(" tramp="); puthex_((uint32_t)(uintptr_t)&trampoline);
    puts_(" tlen="); puthex_(tlen);
    puts_("\n  temp="); puthex_(TEMP_BASE);
#ifndef RAM_TEST
    puts_(" slotC dst="); puthex_(SLOT_C_DST);
    puts_(" slotB dst="); puthex_(SLOT_B_DST);
#else
    puts_(" dst="); puthex_(COPY_DST);
#endif
    puts_("\n");

    /* 1) reset held, or serial 'b' during the short prompt window: try slot C */
    reset_pressed = reset_button_pressed();
    if (!reset_pressed) {
        puts_("[shim] press 'b' for slot C bootweb (waiting)...\n");
        serial_key = serial_bootweb_key();
        if (serial_key)
            puts_("[shim] serial key -> probing slot C bootweb\n");
        else
            puts_("[shim] no key -> skip slot C, use slot B\n");
    } else {
        puts_("[shim] reset pressed -> probing slot C bootweb\n");
    }
    if (!reset_pressed && !serial_key) {
        /* fall through to slot B */
    } else {
        puts_("[shim] slot C: reading header ");
        puthex_(SLOT_C_HDR);
        puts_(" ...\n");
        rc = flash_read_page(SLOT_C_HDR, (uint8_t *)(uintptr_t)HDR_BUF, 0x800u);
        if (rc) {
            puts_("[shim] slot C: header READ FAIL rc="); puthex_((uint32_t)rc); puts_(" -> fallback\n");
        } else {
            hm = h->magic; hv = h->version; hl = h->length; hc = h->crc32;
            puts_("[shim] slot C: magic="); puthex_(hm);
            puts_(" version="); puthex_(hv);
            puts_(" len="); puthex_(hl);
            puts_(" crc32="); puthex_(hc); puts_("\n");
            if (hm != SLOT_C_MAGIC || (hv != SLOT_C_VERSION && hv != SLOT_C_VERSION2)) {
                puts_("[shim] slot C: empty/invalid header -> fallback\n");
            } else if (hl == 0u || hl > SLOT_C_MAX || (hv == SLOT_C_VERSION && (hl & 3u))) {
                puts_("[shim] slot C: bad length -> fallback\n");
            } else {
                int hdr_ok = 1;
                if (hv == SLOT_C_VERSION2) {
                    static const char board_id[] = "zx279128s-z500";
                    uint8_t *hb = (uint8_t *)(uintptr_t)HDR_BUF;
                    uint32_t saved, calc, j;
                    if (h->header_len != 0x800u) {
                        puts_("[shim] slot C: v2 bad header_len -> fallback\n");
                        hdr_ok = 0;
                    }
                    for (j = 0; hdr_ok && j < 16u; j++) {
                        uint8_t exp = (j < (uint32_t)(sizeof(board_id) - 1u)) ?
                                      (uint8_t)board_id[j] : 0u;
                        if (h->board_id[j] != exp) {
                            puts_("[shim] slot C: v2 board mismatch -> fallback\n");
                            hdr_ok = 0;
                        }
                    }
                    if (hdr_ok) {
                        saved = h->header_crc;
                        hb[0x14] = hb[0x15] = hb[0x16] = hb[0x17] = 0;
                        calc = crc32_calc(hb, 0x800u);
                        hb[0x14] = (uint8_t)saved;
                        hb[0x15] = (uint8_t)(saved >> 8);
                        hb[0x16] = (uint8_t)(saved >> 16);
                        hb[0x17] = (uint8_t)(saved >> 24);
                        if (calc != saved) {
                            puts_("[shim] slot C: v2 header CRC MISMATCH -> fallback\n");
                            hdr_ok = 0;
                        }
                    }
                }
                if (!hdr_ok) {
                    /* fallback to slot B */
                } else {
                puts_("[shim] slot C: reading payload -> "); puthex_(TEMP_BASE);
                puts_(" ...\n");
                for (page = 0; page < hl; page += 2048u) {
                    rc = flash_read_page(SLOT_C_PAYLOAD + page,
                                         (uint8_t *)(uintptr_t)(TEMP_BASE + page), 2048u);
                    if (rc) {
                        puts_("[shim] slot C: payload READ FAIL at +"); puthex_(page);
                        puts_(" rc="); puthex_((uint32_t)rc); puts_("\n");
                        break;
                    }
                }
                if (rc == 0) {
                    crc = crc32_calc((const uint8_t *)(uintptr_t)TEMP_BASE, hl);
                    puts_("[shim] slot C: read crc32="); puthex_(crc);
                    puts_(" first="); puthex_(*(const volatile uint32_t *)(uintptr_t)TEMP_BASE);
                    puts_("\n");
                    if (crc == hc) {
                        chosen = 1; chosen_len = (hl + 3u) & ~3u;
                        chosen_data_len = hl; chosen_crc = crc;
#ifndef RAM_TEST
                        chosen_dst = SLOT_C_DST;
                        chosen_entry = SLOT_C_ENTRY;
#endif
                        puts_("[shim] slot C: CRC OK -> SELECTED (bootweb)\n");
                    } else {
                        puts_("[shim] slot C: CRC MISMATCH (want "); puthex_(hc);
                        puts_(") -> fallback to slot B\n");
                    }
                }
                }
            }
        }
    }

    /* 2) slot B: stock stage-2 copy, fixed payload length and CRC */
    if (!chosen) {
        puts_("[shim] slot B: reading flash "); puthex_(STAGE2_SRC);
        puts_("+"); puthex_(STAGE2_LEN); puts_(" -> "); puthex_(TEMP_BASE); puts_(" ...\n");
        rc = 0;
        for (page = 0; page < STAGE2_LEN; page += 2048u) {
            rc = flash_read_page(STAGE2_SRC + page,
                                 (uint8_t *)(uintptr_t)(TEMP_BASE + page), 2048u);
            if (rc) {
                puts_("[shim] slot B: READ FAIL at +"); puthex_(page);
                puts_(" rc="); puthex_((uint32_t)rc); puts_("\n");
                for (;;) { }
            }
        }
        crc = crc32_calc((const uint8_t *)(uintptr_t)TEMP_BASE, STAGE2_LEN);
        puts_("[shim] slot B: read crc32="); puthex_(crc);
        puts_(" first="); puthex_(*(const volatile uint32_t *)(uintptr_t)TEMP_BASE);
        puts_("\n");
        if (crc != STAGE2_CRC_EXP) {
            puts_("[shim] CRC MISMATCH (want "); puthex_(STAGE2_CRC_EXP);
            puts_(") - halting without jump\n");
            for (;;) { }
        }
        chosen = 2; chosen_len = STAGE2_LEN; chosen_data_len = STAGE2_LEN; chosen_crc = crc;
#ifndef RAM_TEST
        chosen_dst = SLOT_B_DST;
        chosen_entry = SLOT_B_ENTRY;
#endif
        puts_("[shim] slot B: CRC OK -> SELECTED\n");
    }
    len = chosen_len;
    (void)chosen_crc;

    /* 3) relocate the trampoline to TRAMP_ADDR and call it there */
    copy_bytes((uint8_t *)(uintptr_t)TRAMP_ADDR, (const uint8_t *)(uintptr_t)&trampoline, tlen);
    puts_("[shim] trampoline copied to "); puthex_(TRAMP_ADDR);
    puts_(", calling tramp(src=0x44000000, dst=");
#ifdef RAM_TEST
    puthex_(COPY_DST);
#else
    puthex_(chosen_dst);
#endif
    puts_(", len="); puthex_(len);
    puts_(", entry=");
#ifdef RAM_TEST
    puthex_((uint32_t)(uintptr_t)&marker);
#else
    puthex_(chosen_entry);
#endif
    puts_(")\n");

#ifdef RAM_TEST
    ((tramp_fn)(uintptr_t)TRAMP_ADDR)(TEMP_BASE, COPY_DST, len, (uint32_t)(uintptr_t)&marker);
    /* returned here via marker -> normal call return */
    {
        uint32_t c2 = crc32_calc((const uint8_t *)(uintptr_t)COPY_DST, chosen_data_len);
        puts_("[shim] dst crc32="); puthex_(c2);
        puts_(c2 == chosen_crc ? " MATCH: copy verified\n" : " MISMATCH: copy BAD\n");
        puts_("[shim] RAM TEST DONE (returning to U-Boot)\n");
    }
    return 0;
#else
    ((tramp_fn)(uintptr_t)TRAMP_ADDR)(TEMP_BASE, chosen_dst, len, chosen_entry);
    puts_("[shim] BUG: trampoline returned\n");
    for (;;) { }
#endif
}

/* ---------------- entry stub ---------------- */
__attribute__((section(".text.entry"), naked, used))
void shim_entry(void)
{
#ifdef RAM_TEST
    /* preserve U-Boot's sp/lr across our own stack switch and return */
    __asm__ volatile(
        "mov  r4, sp\n\t"
        "mov  r5, lr\n\t"
        "ldr  sp, =0x44FF0000\n\t"
        "bl   shim_main\n\t"
        "mov  sp, r4\n\t"
        "mov  lr, r5\n\t"
        "bx   lr\n\t"
        ::: "memory");
#else
    __asm__ volatile(
        "ldr  sp, =0x44FF0000\n\t"
        "bl   shim_main\n\t"
        "1: b 1b\n\t"
        ::: "memory");
#endif
}