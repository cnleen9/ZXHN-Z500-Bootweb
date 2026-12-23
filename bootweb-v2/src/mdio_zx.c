/* SPDX-License-Identifier: GPL-2.0-only */
/* ZX279128S MDIO controller at 0x9a101000, LSP1 gate at 0x9a100004. */
#include "bw_eth.h"
#include "bw_console.h"
#include "bw_time.h"

#define LSP1_GATE   0x9a100004u
#define MDIO_BASE   0x9a101000u
#define MDIO_DATA_WR 0x04u
#define MDIO_DATA_RD 0x08u
#define MDIO_CFG     0x0cu
#define MDIO_STATUS  0x10u
#define MDIO_CMD     0x14u

#define MDIO_STATUS_DONE  0x1u
#define MDIO_CMD_REG(v)   ((v) & 0x1fu)
#define MDIO_CMD_ADDR(v)  (((v) & 0x1fu) << 5)
#define MDIO_CMD_WR       0x400u
#define MDIO_CMD_RD       0x800u
#define MDIO_CMD_CLK_DIV  0x1000u
#define MDIO_CMD_START    0x4000u

#define TOPCRM_BASE     0x94000000u
#define TOPCRM_SERDES   0x08u
#define TOPCRM_CLK_EN   0x14u
#define TOPCRM_REF_CLK  0x4cu
#define TOPCRM_REF_PLL  0x50u
#define TOPCRM_REF_FRAC 0x54u

static inline uint32_t r32(uint32_t a)
{
    return *(volatile uint32_t *)(uintptr_t)a;
}
static inline void w32(uint32_t a, uint32_t v)
{
    *(volatile uint32_t *)(uintptr_t)a = v;
}

/* Vendor U-Boot board bring-up (ref_clk_set(0) -> pll_cfg_fractional)
 * starts the TOPCRM reference PLL before the switch/MAC are reset.  Cold
 * power-on leaves 0x94000050 in reset (bit31 set), so without this the
 * MAC receives octets but never delivers frames to RX DMA. */
static void topcrm_ref_pll_init(void)
{
    uint32_t v;

    /* Pre-condition: put PLL in reset before reprogramming. */
    v = r32(TOPCRM_BASE + TOPCRM_REF_PLL);
    v &= ~0x80000000u;
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);

    /* pll_cfg_fractional(base, refdiv=1, fbdiv=93, frac=0x4fdf3b,
     *                    pd1=5, pd2=3) as executed by U-Boot ref_clk_set(0). */
    v = r32(TOPCRM_BASE + TOPCRM_REF_PLL);
    v |= 0x80000000u;                    /* assert PLL reset */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);
    v &= ~0x08000000u;                   /* clear bit27 */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);
    v &= ~0x01000000u;                   /* clear bit24 */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);
    v = (v & ~0x00fc0000u) | (1u << 18); /* r1=1 << 18 */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);
    v = (v & ~0x0003ffc0u) | (93u << 6); /* fbdiv=93 */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);
    v = (v & ~0x00000038u) | (5u << 3);  /* pd1=5 */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);
    v = (v & ~0x00000007u) | 3u;         /* pd2=3 */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);

    v = r32(TOPCRM_BASE + TOPCRM_REF_FRAC);
    v &= ~0x08000000u;
    w32(TOPCRM_BASE + TOPCRM_REF_FRAC, v);
    v |= 0x04000000u;
    w32(TOPCRM_BASE + TOPCRM_REF_FRAC, v);
    v &= ~0x02000000u;
    w32(TOPCRM_BASE + TOPCRM_REF_FRAC, v);
    v &= ~0x01000000u;
    w32(TOPCRM_BASE + TOPCRM_REF_FRAC, v);
    v = (v & 0xff000000u) | 0x004fdf3bu; /* frac */
    w32(TOPCRM_BASE + TOPCRM_REF_FRAC, v);
    bw_delay_us(1000);

    v = r32(TOPCRM_BASE + TOPCRM_REF_PLL);
    v &= ~0x80000000u;                   /* release PLL reset */
    w32(TOPCRM_BASE + TOPCRM_REF_PLL, v);
    bw_delay_us(10000);
}

/* Z500 has no PON transceiver, and we deliberately do NOT touch the
 * 0x9fe00000 SerDes register block (reading it on a cold boot hangs the
 * CPU).  However the vendor U-Boot board bring-up still pulses bits 5/4
 * of TOPCRM 0x08 around its gpon_serdes_init(); on a cold boot without
 * those bits set, GLB_PORT_CLK_EN (0x9204001c) never self-clears, so the
 * switch reset/init below runs with its port-clock request stuck and
 * MAC0 counts RX octets but delivers nothing to RX DMA.  Reproduce only
 * the two TOPCRM bit pulses here, before the switch is reset. */
static void topcrm_serdes_clk_release(void)
{
    uint32_t a = TOPCRM_BASE + TOPCRM_SERDES;
    uint32_t v = r32(a);

    v &= ~0x20u;
    w32(a, v);
    bw_delay_us(100);
    v |= 0x20u;
    w32(a, v);
    bw_delay_us(100);
    v |= 0x10u;
    w32(a, v);
    bw_delay_us(1000);
    bw_printf("[mdio] serdes_clk=%08x\n", r32(a));
}

int bw_mdio_init(void)
{
    uint32_t v;

    topcrm_ref_pll_init();
    bw_printf("[mdio] pll=%08x/%08x\n",
              r32(TOPCRM_BASE + TOPCRM_REF_PLL),
              r32(TOPCRM_BASE + TOPCRM_REF_FRAC));
    topcrm_serdes_clk_release();

    /* The vendor U-Boot board bring-up enables bits 0..8 of TOPCRM 0x4c
     * (before it touches the PHY) and waits briefly; these gates supply
     * the internal switch/PHY reference clocks.  SPL leaves them off, so
     * a cold boot without U-Boot sees all-ones on every PHY register. */
    v = r32(TOPCRM_BASE + TOPCRM_REF_CLK);
    w32(TOPCRM_BASE + TOPCRM_REF_CLK, v | 0x1ffu);
    bw_delay_us(50000);

    /* LSP1 PCLK (bit5), LSP1_100M (bit7), LSP1_ACLK (bit8). */
    v = r32(TOPCRM_BASE + TOPCRM_CLK_EN);
    w32(TOPCRM_BASE + TOPCRM_CLK_EN, v | ((1u << 5) | (1u << 7) | (1u << 8)));
    (void)r32(TOPCRM_BASE + TOPCRM_CLK_EN);

    /* MDIO pclk+wclk gate, work-clock divider, and the two auxiliary
     * gates.  The vendor U-Boot board init writes 0x0001381b here before
     * touching the bus: divider 39 gives a 2.5 MHz MDIO clock. */
    w32(LSP1_GATE, 0x0001381bu);
    bw_delay_us(50000);
    bw_printf("[mdio] ref_clk=%08x clk_en=%08x gate=%08x\n",
              r32(TOPCRM_BASE + TOPCRM_REF_CLK),
              r32(TOPCRM_BASE + TOPCRM_CLK_EN), r32(LSP1_GATE));
    if ((r32(LSP1_GATE) & 3u) != 3u)
        return -1;

    v = r32(MDIO_BASE + MDIO_CMD);
    v &= ~(MDIO_CMD_START | (1u << 15) | (1u << 13));
    v |= MDIO_CMD_CLK_DIV;
    w32(MDIO_BASE + MDIO_CMD, v);
    w32(MDIO_BASE + MDIO_STATUS, 0);
    w32(MDIO_BASE + MDIO_CFG, 0);
    return 0;
}

static int mdio_xfer(uint32_t op, int phy, int reg, uint16_t data)
{
    uint32_t cmd, i;

    if (phy < 0 || phy > 31 || reg < 0 || reg > 31)
        return -1;
    w32(MDIO_BASE + MDIO_CMD, r32(MDIO_BASE + MDIO_CMD) & ~MDIO_CMD_START);
    w32(MDIO_BASE + MDIO_STATUS, 0);
    cmd = r32(MDIO_BASE + MDIO_CMD);
    cmd &= ~(MDIO_CMD_WR | MDIO_CMD_RD | 0x1fu | (0x1fu << 5));
    cmd |= op | MDIO_CMD_ADDR(phy) | MDIO_CMD_REG(reg);
    if (op == MDIO_CMD_WR)
        w32(MDIO_BASE + MDIO_DATA_WR, data);
    w32(MDIO_BASE + MDIO_CMD, cmd | MDIO_CMD_START);
    for (i = 0; i < 100000u; i++) {
        if (r32(MDIO_BASE + MDIO_STATUS) & MDIO_STATUS_DONE) {
            w32(MDIO_BASE + MDIO_STATUS, 0);
            w32(MDIO_BASE + MDIO_CMD,
                r32(MDIO_BASE + MDIO_CMD) & ~MDIO_CMD_START);
            return 0;
        }
        bw_delay_us(1);
    }
    w32(MDIO_BASE + MDIO_CMD, r32(MDIO_BASE + MDIO_CMD) & ~MDIO_CMD_START);
    return -2;
}

int bw_mdio_read(int phy, int reg)
{
    if (mdio_xfer(MDIO_CMD_RD, phy, reg, 0))
        return -1;
    return (int)(r32(MDIO_BASE + MDIO_DATA_RD) & 0xffffu);
}

int bw_mdio_write(int phy, int reg, uint16_t val)
{
    return mdio_xfer(MDIO_CMD_WR, phy, reg, val);
}

/* Vendor U-Boot runs this ZX279051 internal-PHY init at every boot before
 * cspboot (0x47f1f780).  It uses C22 reg 16 as an indirect register address
 * and reg 17 as data, and finally sets bit15 of reg 22.  Without it a cold
 * boot has link up but the PHY's host-side (Uni) profile is unconfigured:
 * the switch/MAC0 sees rx octets (rxo) but never delivers a valid frame to
 * RX DMA (rxuc/rxmc/rxbc stay 0, rx_ok=0). */
static void bw_phy_vendor_init(int phy)
{
    uint32_t strap;
    uint16_t code;
    static const struct {
        uint16_t addr;
        uint16_t val;
    } init_seq[] = {
        { 0xb407, 0x001c },
        { 0xb406, 0x001e },
        { 0xb404, 0x0018 },
    };
    static const struct {
        uint16_t addr;
        uint16_t val;
    } init_tail[] = {
        { 0xb651, 0x0004 },
        { 0xb410, 0x0007 },
        { 0xb644, 0x0002 },
        { 0xbc01, 0x0001 },
        { 0xbc02, 0x0001 },
        { 0xbc03, 0x0001 },
        { 0xbc04, 0x0001 },
    };
    unsigned int i;
    int v;

    for (i = 0; i < sizeof(init_seq) / sizeof(init_seq[0]); i++) {
        (void)bw_mdio_write(phy, 16, init_seq[i].addr);
        (void)bw_mdio_write(phy, 17, init_seq[i].val);
    }

    /*
     * 0xb640 selects the host-side speed/profile from the SoC straps:
     * U-Boot checks 0x9a107000|0x9a107004, then bits[16:15] of 0x9a10700c.
     */
    code = 0x1c;
    if (r32(0x9a107000u) | r32(0x9a107004u)) {
        strap = (r32(0x9a10700cu) >> 15) & 3u;
        code = (uint16_t)(strap == 1 ? 0x19 :
                          strap == 2 ? 0x1b :
                          strap == 3 ? 0x15 : 0x1c);
    }
    (void)bw_mdio_write(phy, 16, 0xb640);
    (void)bw_mdio_write(phy, 17, code);

    for (i = 0; i < sizeof(init_tail) / sizeof(init_tail[0]); i++) {
        (void)bw_mdio_write(phy, 16, init_tail[i].addr);
        (void)bw_mdio_write(phy, 17, init_tail[i].val);
    }
    (void)bw_mdio_write(phy, 30, 0);
    v = bw_mdio_read(phy, 22);
    if (v >= 0)
        (void)bw_mdio_write(phy, 22, (uint16_t)((v | 0x8000) & 0xffff));
    bw_delay_us(1000);
}

int bw_phy_bringup(int phy)
{
    int bmcr, bmsr, i;

    bw_phy_vendor_init(phy);

    bmcr = bw_mdio_read(phy, 0);
    if (bmcr < 0)
        return -1;
    /* Always restart auto-negotiation.  On a warm CPU reboot the PHY keeps
     * its previous link-up state (BMCR=0x1040, no restart bit), and the
     * switch then links up before MAC0 is ready, leaving RX completely
     * dead.  A forced AN restart reproduces the clean cold-boot link
     * cycle (link down -> link up -> MAC enable) in both cases. */
    bmcr &= ~0x0800;
    bmcr |= 0x1200; /* AN enable + restart */
    (void)bw_mdio_write(phy, 0, (uint16_t)bmcr);
    bw_delay_us(20000);
    (void)bw_mdio_read(phy, 1); /* clear link latch */
    for (i = 0; i < 40; i++) {
        bmsr = bw_mdio_read(phy, 1);
        if (bmsr >= 0 && (bmsr & 0x0004))
            return 1;
        bw_delay_us(10000);
    }
    return 0;
}