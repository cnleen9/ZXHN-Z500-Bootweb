/* SPDX-License-Identifier: GPL-2.0-only */
/* ZWRT chain-load shim for ZX279128S (ZTE Z500) - P3 v4
 *
 * Design boundary: SPL and the stock stage-2/U-Boot stay untouched. Only this
 * shim in mtd1 block 1 changes; it selects between slot C custom U-Boot A/B,
 * slot C bootweb and the stock stage-2 in slot B.
 *
 * Flash layout (all 128 KiB block aligned):
 *   0x7E00000  Copy A: 2 KiB BWUB header + up to 382 KiB custom U-Boot
 *   0x7E60000  Copy B: 2 KiB BWUB header + up to 382 KiB custom U-Boot
 *   0x7EC0000  slot C bootweb: ZSWC v2 header + payload (one 128 KiB block)
 *   0x7EE0000  BWMETA (unchanged)
 *   0x7F00000  slot B stock stage-2 copy (fallback / stock boot)
 *
 * BWUB header (2 KiB, little endian):
 *   0x00 magic        "BWUB" in flash byte order (u32 0x42555742)
 *   0x04 version      1
 *   0x08 image_len    payload length, 1..0x5F800
 *   0x0C load_addr    0x47F00000
 *   0x10 entry_addr   0x47F00000
 *   0x14 payload_crc  IEEE CRC32 of payload
 *   0x18 header_crc   IEEE CRC32 of the 2 KiB header with this field zeroed
 *   0x1C seq          upgrade sequence; highest valid seq wins (A wins ties)
 *   0x20 flags        0
 *   0x24 header_len   0x800
 *   0x28 build_id[16]
 *   0x38 board_id[16] "zx279128s-z500" NUL padded
 *   0x48 image_type   0 (U-Boot)
 *
 * Boot policy:
 *   - no key: boot slot C A/B custom U-Boot (highest valid seq; invalid copy
 *             falls back to the other, then to slot B stock stage-2).
 *   - 'c':   boot slot C bootweb (0x7EC0000 -> RAM 0x43000000); invalid
 *             bootweb falls back to slot B stock stage-2.
 *   - 'b' or 's': force stock slot B.
 *   - 'a':   prefer slot C Copy A (development/debug override).
 *   - reset held: boot slot C bootweb (same as 'c').
 *
 * RAM_TEST build is linked at 0x43000000, copies to 0x47000000 and returns to
 * U-Boot through a marker. The flash build is linked at 0x47F00000 and jumps
 * to entry exactly like the stock stage-2 chain.
 */
#include <stdint.h>
#include <stddef.h>

#ifndef RAM_TEST
#define LINK_ENTRY_ADDR  0x47F00000u
#define UBOOT_DST        0x47F00000u
#define UBOOT_ENTRY      0x47F00000u
#else
#define LINK_ENTRY_ADDR  0x43000000u
#define COPY_DST         0x47000000u
#define UBOOT_DST        0x47F00000u
#define UBOOT_ENTRY      0x47F00000u
#endif

#define STACK_TOP        0x44FF0000u
#define TEMP_BASE        0x44000000u
#define TRAMP_ADDR       0x43F00000u
#define HDR_BUF          0x43E00000u

/* Reset button: GPIO0 line 6, active low (0 = pressed). */
#define LSP0_CRM_BASE    0x94400000u
#define LSP0_GPIO_CLK    0x1cu
#define GPIO0_BASE       0x94407000u
#define GPIO_DATA        0x14u
#define RESET_BIT        6u

/* Slot B: verbatim copy of stock mtd1 stage-2 (header + 0x50000 payload). */
#define STAGE2_SRC       0x7F00800u
#define STAGE2_LEN       0x50000u
#define STAGE2_CRC_EXP   0x5523f32eu

/* Slot C A/B copies. BWMETA at 0x7EE0000 is not touched by this shim. */
#define SLOTC_A_BASE     0x7E00000u
#define SLOTC_B_BASE     0x7E60000u
#define SLOTC_COPY_SIZE  0x60000u
#define BWUB_HDR_SIZE    0x800u
#define UBOOT_MAX_LEN    (SLOTC_COPY_SIZE - BWUB_HDR_SIZE) /* 0x5F800 */
#define BWUB_MAGIC       0x42555742u /* flash bytes: 42 57 55 42 = "BWUB" */
#define BWUB_VERSION     1u
#define UBOOT_LOAD_ADDR  0x47F00000u
#define UBOOT_ENTRY_ADDR 0x47F00000u

/* Slot C bootweb (one 128 KiB block after Copy A/B). ZSWC v2 header. */
#define SLOTC_BOOTWEB_BASE     0x7EC0000u
#define SLOTC_BOOTWEB_SIZE     0x20000u
#define SLOTC_BOOTWEB_HDR_SIZE 0x800u
#define SLOTC_BOOTWEB_MAX_LEN  (SLOTC_BOOTWEB_SIZE - SLOTC_BOOTWEB_HDR_SIZE)
#define ZSWC_MAGIC             0x4357535Au /* "ZSWC" */
#define ZSWC_VERSION2          2u
#define BOOTWEB_DST            0x43000000u
#define BOOTWEB_ENTRY          0x43000000u

struct bwub_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t image_len;
    uint32_t load_addr;
    uint32_t entry_addr;
    uint32_t payload_crc;
    uint32_t header_crc;
    uint32_t seq;
    uint32_t flags;
    uint32_t header_len;
    uint8_t  build_id[16];
    uint8_t  board_id[16];
    uint32_t image_type;
};

struct ub_copy {
    uint32_t base;
    uint32_t seq;
    uint32_t len;
    uint32_t crc;
    uint32_t flags;
    int      hdr_ok;
};

struct zswc_hdr {
    uint32_t magic;
    uint32_t version;
    uint32_t payload_len;
    uint32_t payload_crc;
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

#define CMD_PAGE_READ_OP    0x13u
#define CMD_PAGE_READ_CFG   0x10u
#define CMD_PAGE_READ_MODE  0x0040u
#define CMD_READ_CACHE_OP   0x3bu
#define CMD_READ_CACHE_CFG  0x16u
#define CMD_READ_CACHE_MODE 0x1024u
#define CMD_GET_FEAT_OP     0x0fu
#define CMD_GET_FEAT_CFG    0x12u
#define CMD_GET_FEAT_MODE   0x0000u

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

/* ---------------- position-independent trampoline ------------------------ */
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

/* Poll UART for a short (~2 s) window. Return: 0 none, 1 Copy A,
 * 2 stock slot B, 3 slot C bootweb. */
static int serial_menu_key(void)
{
    uint32_t i;
    for (i = 0; i < 60u; i++) {
        uint32_t fr = *(volatile uint32_t *)(UART_BASE + 0x14u);
        if ((fr & 0x10u) == 0u) {
            uint32_t c = *(volatile uint32_t *)(UART_BASE + 0x04u) & 0xffu;
            if (c == 'a' || c == 'A') return 1;
            if (c == 'b' || c == 'B' || c == 's' || c == 'S') return 2;
            if (c == 'c' || c == 'C') return 3;
        }
        delay_loops(40000u);
    }
    return 0;
}

static int board_id_ok(const uint8_t *p)
{
    static const char want[] = "zx279128s-z500";
    uint32_t j;
    for (j = 0; j < 16u; j++) {
        uint8_t exp = (j < (uint32_t)(sizeof(want) - 1u)) ? (uint8_t)want[j] : 0u;
        if (p[j] != exp)
            return 0;
    }
    return 1;
}

/* Read and validate a 2 KiB BWUB header. Fills c on success. */
static int read_ub_header(uint32_t base, struct ub_copy *c)
{
    const volatile struct bwub_hdr *h = (const volatile struct bwub_hdr *)(uintptr_t)HDR_BUF;
    uint8_t *hb = (uint8_t *)(uintptr_t)HDR_BUF;
    uint32_t saved, calc;
    int rc;

    c->base = base;
    c->seq = 0;
    c->len = 0;
    c->crc = 0;
    c->flags = 0;
    c->hdr_ok = 0;

    rc = flash_read_page(base, hb, BWUB_HDR_SIZE);
    if (rc) {
        puts_("[shim] header read fail at "); puthex_(base);
        puts_(" rc="); puthex_((uint32_t)rc); puts_("\n");
        return -1;
    }
    if (h->magic != BWUB_MAGIC || h->version != BWUB_VERSION ||
        h->header_len != BWUB_HDR_SIZE) {
        puts_("[shim] no valid BWUB header at "); puthex_(base);
        puts_(" magic="); puthex_(h->magic); puts_("\n");
        return -1;
    }
    if (h->image_len == 0u || h->image_len > UBOOT_MAX_LEN) {
        puts_("[shim] bad image_len at "); puthex_(base);
        puts_(" len="); puthex_(h->image_len); puts_("\n");
        return -1;
    }
    if (h->load_addr != UBOOT_LOAD_ADDR || h->entry_addr != UBOOT_ENTRY_ADDR ||
        h->image_type != 0u) {
        puts_("[shim] bad load/entry/type at "); puthex_(base); puts_("\n");
        return -1;
    }
    if (!board_id_ok((const uint8_t *)&h->board_id[0])) {
        puts_("[shim] board_id mismatch at "); puthex_(base); puts_("\n");
        return -1;
    }
    saved = h->header_crc;
    hb[0x18] = hb[0x19] = hb[0x1a] = hb[0x1b] = 0;
    calc = crc32_calc(hb, BWUB_HDR_SIZE);
    hb[0x18] = (uint8_t)saved;
    hb[0x19] = (uint8_t)(saved >> 8);
    hb[0x1a] = (uint8_t)(saved >> 16);
    hb[0x1b] = (uint8_t)(saved >> 24);
    if (calc != saved) {
        puts_("[shim] header CRC mismatch at "); puthex_(base);
        puts_(" calc="); puthex_(calc); puts_(" want="); puthex_(saved); puts_("\n");
        return -1;
    }

    c->seq = h->seq;
    c->len = h->image_len;
    c->crc = h->payload_crc;
    c->flags = h->flags;
    c->hdr_ok = 1;
    puts_("[shim] "); puts_(base == SLOTC_A_BASE ? "Copy A" : "Copy B");
    puts_(" header OK seq="); puthex_(c->seq);
    puts_(" len="); puthex_(c->len); puts_(" crc="); puthex_(c->crc); puts_("\n");
    return 0;
}

/* Read payload to TEMP_BASE and verify CRC. Leaves payload in TEMP_BASE. */
static int verify_payload(const struct ub_copy *c, const char *name)
{
    uint32_t page, crc;
    int rc;

    puts_("[shim] "); puts_(name); puts_(": reading payload -> ");
    puthex_(TEMP_BASE); puts_("\n");
    for (page = 0; page < c->len; page += 2048u) {
        rc = flash_read_page(c->base + BWUB_HDR_SIZE + page,
                             (uint8_t *)(uintptr_t)(TEMP_BASE + page), 2048u);
        if (rc) {
            puts_("[shim] "); puts_(name); puts_(": READ FAIL at +");
            puthex_(page); puts_(" rc="); puthex_((uint32_t)rc); puts_("\n");
            return -1;
        }
    }
    crc = crc32_calc((const uint8_t *)(uintptr_t)TEMP_BASE, c->len);
    puts_("[shim] "); puts_(name); puts_(": payload crc="); puthex_(crc);
    if (crc != c->crc) {
        puts_(" want="); puthex_(c->crc); puts_(" -> MISMATCH\n");
        return -1;
    }
    puts_(" -> CRC OK\n");
    return 0;
}

static int load_stock_stage2(void)
{
    uint32_t page, crc;
    int rc;

    puts_("[shim] slot B: reading stock stage-2 "); puthex_(STAGE2_SRC);
    puts_("+"); puthex_(STAGE2_LEN); puts_(" -> "); puthex_(TEMP_BASE); puts_("\n");
    for (page = 0; page < STAGE2_LEN; page += 2048u) {
        rc = flash_read_page(STAGE2_SRC + page,
                             (uint8_t *)(uintptr_t)(TEMP_BASE + page), 2048u);
        if (rc) {
            puts_("[shim] slot B: READ FAIL at +"); puthex_(page);
            puts_(" rc="); puthex_((uint32_t)rc); puts_("\n");
            return -1;
        }
    }
    crc = crc32_calc((const uint8_t *)(uintptr_t)TEMP_BASE, STAGE2_LEN);
    puts_("[shim] slot B: read crc32="); puthex_(crc);
    if (crc != STAGE2_CRC_EXP) {
        puts_(" want="); puthex_(STAGE2_CRC_EXP); puts_(" -> MISMATCH\n");
        return -2;
    }
    puts_(" -> CRC OK -> SELECTED (stock slot B)\n");
    return 0;
}

/* Validate and load slot C bootweb (ZSWC v2) into TEMP_BASE.
 * On success returns 0 and fills *out_len / *out_crc. The payload is left in
 * TEMP_BASE ready for the trampoline. */
static int load_slotc_bootweb(uint32_t *out_len, uint32_t *out_crc)
{
    const volatile struct zswc_hdr *h = (const volatile struct zswc_hdr *)(uintptr_t)HDR_BUF;
    uint8_t *hb = (uint8_t *)(uintptr_t)HDR_BUF;
    uint32_t saved, calc, len, crc, page;
    int rc;

    puts_("[shim] slot C bootweb: reading header "); puthex_(SLOTC_BOOTWEB_BASE);
    puts_(" ...\n");
    rc = flash_read_page(SLOTC_BOOTWEB_BASE, hb, SLOTC_BOOTWEB_HDR_SIZE);
    if (rc) {
        puts_("[shim] bootweb: header READ FAIL rc="); puthex_((uint32_t)rc); puts_("\n");
        return -1;
    }
    if (h->magic != ZSWC_MAGIC || h->version != ZSWC_VERSION2 ||
        h->header_len != SLOTC_BOOTWEB_HDR_SIZE) {
        puts_("[shim] bootweb: absent/invalid header magic="); puthex_(h->magic);
        puts_(" ver="); puthex_(h->version); puts_("\n");
        return -2;
    }
    len = h->payload_len;
    if (len == 0u || len > SLOTC_BOOTWEB_MAX_LEN) {
        puts_("[shim] bootweb: bad payload len="); puthex_(len); puts_("\n");
        return -3;
    }
    if (!board_id_ok((const uint8_t *)&h->board_id[0])) {
        puts_("[shim] bootweb: board_id mismatch\n");
        return -4;
    }
    saved = h->header_crc;
    hb[0x14] = hb[0x15] = hb[0x16] = hb[0x17] = 0;
    calc = crc32_calc(hb, SLOTC_BOOTWEB_HDR_SIZE);
    hb[0x14] = (uint8_t)saved;
    hb[0x15] = (uint8_t)(saved >> 8);
    hb[0x16] = (uint8_t)(saved >> 16);
    hb[0x17] = (uint8_t)(saved >> 24);
    if (calc != saved) {
        puts_("[shim] bootweb: header CRC mismatch calc="); puthex_(calc);
        puts_(" want="); puthex_(saved); puts_("\n");
        return -5;
    }
    puts_("[shim] bootweb: header OK len="); puthex_(len);
    puts_(" crc="); puthex_(h->payload_crc); puts_("\n");
    for (page = 0; page < len; page += 2048u) {
        rc = flash_read_page(SLOTC_BOOTWEB_BASE + SLOTC_BOOTWEB_HDR_SIZE + page,
                             (uint8_t *)(uintptr_t)(TEMP_BASE + page), 2048u);
        if (rc) {
            puts_("[shim] bootweb: payload READ FAIL at +"); puthex_(page);
            puts_(" rc="); puthex_((uint32_t)rc); puts_("\n");
            return -6;
        }
    }
    crc = crc32_calc((const uint8_t *)(uintptr_t)TEMP_BASE, len);
    puts_("[shim] bootweb: payload crc="); puthex_(crc);
    if (crc != h->payload_crc) {
        puts_(" want="); puthex_(h->payload_crc); puts_(" -> MISMATCH\n");
        return -7;
    }
    puts_(" -> CRC OK\n");
    *out_len = len;
    *out_crc = crc;
    return 0;
}

int shim_main(void)
{
    struct ub_copy copies[2];
    int order[2];
    int reset_pressed, key, mode = 0;
    int target = 0; /* 0 none, 1 Copy A, 2 Copy B, 3 stock slot B, 4 bootweb */
    int i, idx;
    uint32_t chosen_len = 0, chosen_data_len = 0, chosen_crc = 0, len;
    uint32_t chosen_dst = 0, chosen_entry = 0;
    const uint32_t tlen = (uint32_t)(shim_tramp_end - (char *)&trampoline);
    typedef void (*tramp_fn)(uint32_t, uint32_t, uint32_t, uint32_t);

    puts_("\n[shim] ZWRT chain-load shim (P3 v4 slot-C U-Boot/bootweb selector) ");
#ifdef RAM_TEST
    puts_("RAM-TEST at "); puthex_(LINK_ENTRY_ADDR); puts_("\n");
#else
    puts_("FLASH at "); puthex_(LINK_ENTRY_ADDR); puts_("\n");
#endif
    puts_("  slotC U-Boot A="); puthex_(SLOTC_A_BASE);
    puts_(" B="); puthex_(SLOTC_B_BASE);
    puts_(" copySize="); puthex_(SLOTC_COPY_SIZE); puts_("\n");
    puts_("  slotC bootweb="); puthex_(SLOTC_BOOTWEB_BASE);
    puts_(" size="); puthex_(SLOTC_BOOTWEB_SIZE);
    puts_(" maxPayload="); puthex_(SLOTC_BOOTWEB_MAX_LEN); puts_("\n");
    puts_("  slotB stock src="); puthex_(STAGE2_SRC);
    puts_(" len="); puthex_(STAGE2_LEN);
    puts_(" temp="); puthex_(TEMP_BASE); puts_("\n");
#ifndef RAM_TEST
    puts_(" dst_uboot="); puthex_(UBOOT_DST);
    puts_(" dst_bootweb="); puthex_(BOOTWEB_DST); puts_("\n");
#else
    puts_(" dst="); puthex_(COPY_DST); puts_("\n");
#endif

    reset_pressed = reset_button_pressed();
    if (reset_pressed) {
        mode = 3;
        puts_("[shim] reset pressed -> slot C bootweb\n");
    } else {
        puts_("[shim] press 'c'=slot C bootweb, 'b'=slot B stock, 'a'=Copy A; no key=auto slot C U-Boot (waiting)...\n");
        key = serial_menu_key();
        if (key == 1) {
            mode = 1;
            puts_("[shim] serial 'a' -> prefer Copy A\n");
        } else if (key == 2) {
            mode = 2;
            puts_("[shim] serial 'b'/'s' -> force slot B stock\n");
        } else if (key == 3) {
            mode = 3;
            puts_("[shim] serial 'c' -> slot C bootweb\n");
        } else {
            puts_("[shim] no key -> auto select slot C A/B U-Boot\n");
        }
    }

    if (mode == 3) {
        uint32_t blen = 0, bcrc = 0;
        if (load_slotc_bootweb(&blen, &bcrc) == 0) {
            target = 4;
            chosen_len = (blen + 3u) & ~3u;
            chosen_data_len = blen;
            chosen_crc = bcrc;
            chosen_dst = BOOTWEB_DST;
            chosen_entry = BOOTWEB_ENTRY;
            puts_("[shim] bootweb SELECTED len="); puthex_(blen); puts_("\n");
        } else {
            puts_("[shim] bootweb invalid -> fallback to slot B stock\n");
            mode = 2;
        }
    }

    if (target == 0 && mode != 2) {
        puts_("[shim] probing slot C A/B U-Boot copies...\n");
        read_ub_header(SLOTC_A_BASE, &copies[0]);
        read_ub_header(SLOTC_B_BASE, &copies[1]);

        if (mode == 1) {
            order[0] = 0; order[1] = 1;
        } else if (copies[1].hdr_ok &&
                   (!copies[0].hdr_ok || copies[1].seq > copies[0].seq)) {
            order[0] = 1; order[1] = 0;
        } else {
            order[0] = 0; order[1] = 1;
        }

        for (i = 0; i < 2; i++) {
            const char *name;
            idx = order[i];
            if (!copies[idx].hdr_ok)
                continue;
            name = (idx == 0) ? "Copy A" : "Copy B";
            if (verify_payload(&copies[idx], name) == 0) {
                target = idx + 1;
                chosen_len = (copies[idx].len + 3u) & ~3u;
                chosen_data_len = copies[idx].len;
                chosen_crc = copies[idx].crc;
                chosen_dst = UBOOT_DST;
                chosen_entry = UBOOT_ENTRY;
                puts_("[shim] "); puts_(name);
                puts_(" SELECTED seq="); puthex_(copies[idx].seq); puts_("\n");
                break;
            }
            puts_("[shim] "); puts_(name); puts_(" rejected -> next/fallback\n");
        }
        if (target == 0)
            puts_("[shim] no valid slot C U-Boot copy -> fallback to slot B stock\n");
    }

    if (target == 0) {
        if (load_stock_stage2() != 0) {
            puts_("[shim] stock fallback failed - halting without jump\n");
            for (;;) { }
        }
        target = 3;
        chosen_len = STAGE2_LEN;
        chosen_data_len = STAGE2_LEN;
        chosen_crc = STAGE2_CRC_EXP;
        chosen_dst = UBOOT_DST;
        chosen_entry = UBOOT_ENTRY;
    }
    len = chosen_len;
    (void)chosen_crc;
    (void)chosen_data_len;

    /* Relocate the trampoline and jump/copy. */
    copy_bytes((uint8_t *)(uintptr_t)TRAMP_ADDR,
               (const uint8_t *)(uintptr_t)&trampoline, tlen);
    puts_("[shim] trampoline="); puthex_(TRAMP_ADDR);
    puts_(" src="); puthex_(TEMP_BASE);
    puts_(" len="); puthex_(len);
#ifdef RAM_TEST
    (void)chosen_dst;
    (void)chosen_entry;
    puts_(" dst="); puthex_(COPY_DST);
    puts_(" entry=marker\n");
    ((tramp_fn)(uintptr_t)TRAMP_ADDR)(TEMP_BASE, COPY_DST, len,
                                      (uint32_t)(uintptr_t)&marker);
    {
        uint32_t c2 = crc32_calc((const uint8_t *)(uintptr_t)COPY_DST, chosen_data_len);
        puts_("[shim] dst crc32="); puthex_(c2);
        puts_(c2 == chosen_crc ? " MATCH: copy verified\n" : " MISMATCH: copy BAD\n");
        puts_("[shim] RAM TEST DONE (returning to U-Boot)\n");
    }
    return 0;
#else
    puts_(" dst="); puthex_(chosen_dst);
    puts_(" entry="); puthex_(chosen_entry); puts_("\n");
    ((tramp_fn)(uintptr_t)TRAMP_ADDR)(TEMP_BASE, chosen_dst, len, chosen_entry);
    puts_("[shim] BUG: trampoline returned\n");
    for (;;) { }
#endif
}

__attribute__((section(".text.entry"), naked, used))
void shim_entry(void)
{
#ifdef RAM_TEST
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