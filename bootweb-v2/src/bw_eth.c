/* SPDX-License-Identifier: GPL-2.0-only */
/* Native ZX279128S GMAC/switch/BMU/DMA driver for bootweb v2.
 * Ported from the in-tree kernel driver (411-net-zx279128s-eth.patch) with
 * polling TX/RX instead of NAPI; no interrupts are used.
 */
#include "bw_eth.h"
#include "bw_console.h"
#include "bw_time.h"
#include "bw_util.h"
#include <stddef.h>

#define ZX_BASE        0x92000000u
/* Use the same DMA arena base as the vendor U-Boot (0x41000000) instead of
 * the bottom of DRAM: 0x40000000-0x41000000 is occupied by the bootloader /
 * early boot data on this board and is not usable for Ethernet DMA buffers. */
#define ARENA_BASE     0x41000000u

/* Global control */
#define ZX_GLB_RESET        0x000008u
#define ZX_GLB_CLK_CTRL     0x040018u
#define ZX_GLB_PORT_CLK_EN  0x04001cu

/* Switch core */
#define ZX_SW_PORT_FILTER(p) (0x1c0060u + 4u * (p))
#define ZX_SW_FWD_CTRL       0x1cc000u
#define ZX_SPA_UP_REG_PKT_EN 0x1d4000u
#define ZX_SPA_DN_REG_PKT_EN 0x1d4040u
#define ZX_SPA_TRAP_DMAC     0x1d41a0u
#define ZX_SPA_TRAP_PROTO    0x1d41c0u
#define ZX_SPA_TRAP_ETH_TYPE 0x1d41c4u
#define ZX_SPA_PORT_EN(i)    (0x1d428cu + 4u * (i))
#define ZX_SPA_ONU_MAC       0x1d4120u

/* MAC ports */
#define ZX_MAC_BASE     0x200000u
#define ZX_PORT_STRIDE  0x040000u
#define ZX_MAC_PORT(p)  (ZX_MAC_BASE + (p) * ZX_PORT_STRIDE)
#define ZX_MAC_CTRL     0x000u
#define ZX_MAC_CTRL_FD  0x2000u
#define ZX_MAC_CTRL_100 0x4000u
#define ZX_MAC_CTRL_MII 0x8000u
#define ZX_MAC_CTRL_EN  0x3u

/* Traffic manager */
#define ZX_TM_BASE          0x340000u
#define ZX_TM_CTRL          (ZX_TM_BASE + 0x00u)
#define ZX_TM_CONFIG_START  (ZX_TM_BASE + 0x04u)
#define ZX_TM_TAB0_ADDR     (ZX_TM_BASE + 0xe8u)
#define ZX_TM_TAB1_ADDR     (ZX_TM_BASE + 0xecu)
#define ZX_TM_BUF_F0        (ZX_TM_BASE + 0xf0u)
#define ZX_TM_BUF_START     (ZX_TM_BASE + 0xf4u)
#define ZX_TM_BUF_END       (ZX_TM_BASE + 0xf8u)
#define ZX_TM_TAB_LIMIT     (ZX_TM_BASE + 0xfcu)
#define ZX_TM_INT_STATUS    (ZX_TM_BASE + 0x100u)
#define ZX_TM_INT_MASK      (ZX_TM_BASE + 0x104u)
#define ZX_TM_IND_CMD       (ZX_TM_BASE + 0x4014u)
#define ZX_TM_IND_STATUS    (ZX_TM_BASE + 0x4018u)
#define ZX_TM_IND_DATA(i)   (ZX_TM_BASE + 0x401cu + 4u * (i))
#define ZX_TM_TABLE_QUEUE   0u
#define ZX_TM_TABLE_QUEUE_USE 1u
#define ZX_TM_TABLE_RED     2u
#define ZX_TM_TABLE_SCHED   4u
#define ZX_RX_REL_CTRL      (ZX_TM_BASE + 0x4064u)
#define ZX_RX_REL_BUSY      0x1u
#define ZX_RX_REL_DATA      (ZX_TM_BASE + 0x4068u)

/* BMU */
#define ZX_BMU_BASE        (ZX_TM_BASE + 0x8000u)
#define ZX_BMU_CTRL        (ZX_BMU_BASE + 0x00u)
#define ZX_BMU_CFG1        (ZX_BMU_BASE + 0x04u)
#define ZX_BMU_CFG2        (ZX_BMU_BASE + 0x08u)
#define ZX_BMU_BUF_ID      (ZX_BMU_BASE + 0x0cu)
#define ZX_BMU_BUF_FREE    (ZX_BMU_BASE + 0x10u)
#define ZX_BMU_BUF_ALLOC   (ZX_BMU_BASE + 0x14u)
#define ZX_BMU_FREE_STATUS (ZX_BMU_BASE + 0xdcu)
#define ZX_BMU_THRES1      (ZX_BMU_BASE + 0x48u)
#define ZX_BMU_THRES2      (ZX_BMU_BASE + 0x4cu)
#define ZX_BMU_LIMIT1      (ZX_BMU_BASE + 0x58u)
#define ZX_BMU_LIMIT2      (ZX_BMU_BASE + 0x5cu)

/* DMA */
#define ZX_DMA_BASE         (ZX_TM_BASE + 0x10000u)
#define ZX_DMA_CTRL         (ZX_DMA_BASE + 0x00u)
#define ZX_DMA_RX_IRQ_TIMER (ZX_DMA_BASE + 0x30u)
#define ZX_DMA_RX_IRQ_FRAMES (ZX_DMA_BASE + 0x34u)
#define ZX_DMA_RING_CFG     (ZX_DMA_BASE + 0x3cu)
#define ZX_DMA_AREA50       (ZX_DMA_BASE + 0x50u)
#define ZX_DMA_TX_RING      (ZX_DMA_BASE + 0x60u)
#define ZX_DMA_TX_START     (ZX_DMA_BASE + 0x64u)
#define ZX_DMA_RX_QUEUE_CNT(q) (ZX_DMA_BASE + 0x100u + 4u * (q))
#define ZX_DMA_TX_DONE      (ZX_DMA_BASE + 0x68u)
#define ZX_DMA_CTRL_EN      0x000f0000u
#define ZX_DMA_CTRL_BIT21   0x00200000u

#define ZX_NUM_BUFFERS   4096u
#define ZX_BUF_SIZE      2048u
#define ZX_BUF_POOL_SIZE (ZX_NUM_BUFFERS * ZX_BUF_SIZE)
#define ZX_TAB0_ENTRIES  4096u
#define ZX_TAB1_ENTRIES  512u
#define ZX_NUM_TX_DESC   1024u
#define ZX_TX_QUEUE_LIMIT 256u
#define ZX_NUM_RX_DESC   1024u
#define ZX_DESC_SIZE     16u
#define ZX_RX_QUEUES     8u
#define ZX_RX_QUEUE_STRIDE 0x4000u
#define ZX_TAB0_OFFSET   0x800000u
#define ZX_TAB1_OFFSET   0x808000u
#define ZX_RX_OFFSET     0xa00000u
#define ZX_AREA50_OFFSET 0xb00000u
#define ZX_TX_OFFSET     0xc00000u
#define ZX_NUM_PORTS     5

#define PM_WRITE_OFF(off) ((off))

typedef void (*bw_eth_rx_fn)(const uint8_t *frame, uint16_t len);

static uint8_t *const pool = (uint8_t *)(uintptr_t)ARENA_BASE;
static uint8_t *const rx_ring = (uint8_t *)(uintptr_t)(ARENA_BASE + ZX_RX_OFFSET);
static uint8_t *const tx_ring = (uint8_t *)(uintptr_t)(ARENA_BASE + ZX_TX_OFFSET);
static uint32_t rx_cur_idx[ZX_RX_QUEUES];
static uint8_t rx_synced[ZX_RX_QUEUES];
static uint32_t tx_cur_idx, tx_pending;
static uint8_t bmu_alloc_pending;
static uint32_t bmu_free_slots;
static uint8_t own_mac[6];
static int last_rx_port = -1;
static int lan0_up, lan1_up, lan2_up;
/* Temporary bring-up switch: allow port0/WAN so the network stack can be
 * tested even if the lab cable is currently plugged into WAN. Set to 0 for
 * production bootweb (WAN must stay isolated). */
#ifndef BW_ETH_DEBUG_WAN
#define BW_ETH_DEBUG_WAN 1
#endif
static int eth_ready;
static bw_eth_rx_fn rx_cb;

struct eth_stats_local {
    uint32_t tx_ok, tx_drop, tx_err;
    uint32_t rx_ok, rx_bad, rx_drop, rx_release_fail;
    uint32_t bmu_fail, bmu_free_fail;
} st;
static void maybe_scan_links(void);

static inline uint32_t rd(uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(ZX_BASE + off);
}
static inline void wr(uint32_t off, uint32_t v)
{
    *(volatile uint32_t *)(uintptr_t)(ZX_BASE + off) = v;
}
static inline void barrier(void)
{
    __asm__ volatile("dsb" ::: "memory");
}

static int tm_wait_ready(void)
{
    uint32_t i;
    for (i = 0; i < 200000u; i++) {
        if (rd(ZX_TM_IND_STATUS) & 1u)
            return 0;
    }
    return -1;
}

static int tm_write(uint32_t table, uint32_t index, const uint32_t data[4])
{
    int i;
    if (tm_wait_ready())
        return -1;
    wr(ZX_TM_IND_CMD, (index & 0x3fffffu) | ((table & 0x1fu) << 22));
    for (i = 3; i >= 0; i--)
        wr(ZX_TM_IND_DATA((uint32_t)i), data[i]);
    return 0;
}

static int tm_read0(uint32_t table, uint32_t index, uint32_t *data)
{
    if (tm_wait_ready())
        return -1;
    wr(ZX_TM_IND_CMD, (index & 0x3fffffu) | ((table & 0x1fu) << 22) |
                       (1u << 27));
    if (tm_wait_ready())
        return -1;
    *data = rd(ZX_TM_IND_DATA(0));
    return 0;
}

static int tm_init(void)
{
    static const uint32_t queue[4] = {0x00800400u, 0, 0, 0};
    static const uint32_t red[4] = {0x00200020u, 0, 0, 0};
    static const uint32_t sched[4] = {0xff803fffu, 0x0100ff80u, 0x00100200u, 32};
    uint32_t i, used, lim, lo, w;
    int ret;

    for (i = 0; i < 16; i++) {
        used = 0;
        if (!tm_read0(ZX_TM_TABLE_QUEUE_USE, i, &used))
            used = (used & 0x7ffu) + ((used >> 11) & 0x7fffu);
        else
            used = 0;
        lim = 1023u + used;
        lo = lim < 0x7ffu ? lim : 0x7ffu;
        w = lo | ((lim - lo) << 11);
        {
            uint32_t q[4] = {w, 0, 0, 0};
            ret = tm_write(ZX_TM_TABLE_QUEUE, i, q);
        }
        if (ret)
            return ret;
    }
    for (i = 16; i < 400; i++) {
        ret = tm_write(ZX_TM_TABLE_QUEUE, i, queue);
        if (ret)
            return ret;
    }
    for (i = 0; i < 384; i++) {
        ret = tm_write(ZX_TM_TABLE_RED, i, red);
        if (ret)
            return ret;
        ret = tm_write(ZX_TM_TABLE_SCHED, i, sched);
        if (ret)
            return ret;
    }
    return 0;
}

static void dma_enable(int en)
{
    uint32_t v = rd(ZX_DMA_CTRL);
    v &= ~ZX_DMA_CTRL_EN;
    v |= ZX_DMA_CTRL_BIT21 | (en ? ZX_DMA_CTRL_EN : 0u);
    wr(ZX_DMA_CTRL, v);
    (void)rd(ZX_DMA_CTRL);
}

static void port_set_speed(int port, int speed, int full)
{
    uint32_t off = ZX_MAC_PORT((uint32_t)port) + ZX_MAC_CTRL;
    uint32_t v = rd(off);
    if (speed == 1000) {
        /* Match zx_port_set_speed(): clear both MII and 100M bits,
         * keep full duplex.  Leaving _100 set made MAC0 count incoming
         * frames but drop them before RX DMA on a cold-booted switch. */
        v &= ~(ZX_MAC_CTRL_MII | ZX_MAC_CTRL_100);
        v |= ZX_MAC_CTRL_FD;
    } else {
        if (full) {
            v |= ZX_MAC_CTRL_MII | ZX_MAC_CTRL_FD;
        } else {
            v &= ~ZX_MAC_CTRL_FD;
            v |= ZX_MAC_CTRL_MII;
        }
        if (speed == 100)
            v |= ZX_MAC_CTRL_100;
        else
            v &= ~ZX_MAC_CTRL_100;
    }
    wr(off, v);
}

static void port_enable(int port, int en)
{
    uint32_t off = ZX_MAC_PORT((uint32_t)port) + ZX_MAC_CTRL;
    uint32_t v = rd(off);
    if (en)
        v |= ZX_MAC_CTRL_EN;
    else
        v &= ~ZX_MAC_CTRL_EN;
    wr(off, v);
}

static void __attribute__((unused)) trap_dmac(int idx, const uint8_t mac[6])
{
    uint32_t off = ZX_SPA_TRAP_DMAC + (uint32_t)idx * 8u;
    wr(off, ((uint32_t)mac[2] << 24) | ((uint32_t)mac[3] << 16) |
            ((uint32_t)mac[4] << 8) | mac[5]);
    wr(off + 4u, ((uint32_t)mac[0] << 8) | mac[1]);
}

static void hw_reset(void)
{
    int i;
    wr(ZX_GLB_RESET, 0);
    /* Cold power-on needs a longer master-reset pulse than the 10 us
     * kernel pulse (which runs after the bootloader has already reset
     * the switch): with 10 us the WAN PHY links up but MAC0 never sees
     * RX frames.  Keep 20 ms here. */
    bw_delay_us(20000);
    wr(ZX_GLB_RESET, 0xffffffffu);
    for (i = 0; i < ZX_NUM_PORTS; i++)
        port_enable(i, 0);
    dma_enable(0);
    wr(ZX_BMU_CTRL, 0);
}

static void pp_init(void)
{
    wr(0x380000u, 2);
    bw_delay_us(2000);
    wr(0x388004u, 0x000200ffu);
    wr(0x388008u, 0x0000dfdfu);
    wr(0x3881c0u, 0);
    wr(0x388340u, 0xff5ffdffu);
    wr(0x388344u, 0x0000003eu);
    wr(0x388380u, 0x0000003fu);
    wr(0x38863cu, 0xaaaaaaaau);
    wr(0x3881c4u, 0x00005555u);
    wr(0x388188u, 0x000bf874u);
    wr(0x3882c0u, 0x000000ffu);
    wr(0x388300u, 0x0000ffffu);
    wr(0x388304u, 0x0000003eu);
    wr(0x38c080u, 0x0000309au);
    wr(0x38c088u, 0);
    wr(0x38c0ccu, 1);
    wr(0x3a0010u, 0);
    wr(0x3a0014u, 0);
}

static int hw_init(void)
{
    int i;
    uint8_t *tab;

    hw_reset();
    wr(ZX_TM_INT_MASK, 0xffffffffu);
    bw_delay_us(20000);

    wr(ZX_GLB_CLK_CTRL, rd(ZX_GLB_CLK_CTRL) & ~3u);
    wr(ZX_GLB_PORT_CLK_EN, 0x0fu);
    pp_init();

    tab = pool + ZX_TAB0_OFFSET;
    for (i = 0; i < (int)ZX_TAB0_ENTRIES; i++) {
        tab[i * 2] = (uint8_t)(i >> 8);
        tab[i * 2 + 1] = (uint8_t)i;
    }
    tab = pool + ZX_TAB1_OFFSET;
    for (i = 0; i < (int)ZX_TAB1_ENTRIES; i++) {
        tab[i * 2] = (uint8_t)(i >> 8);
        tab[i * 2 + 1] = (uint8_t)i;
    }
    barrier();
    if (tm_init())
        return -1;

    wr(ZX_TM_TAB0_ADDR, ARENA_BASE + ZX_TAB0_OFFSET);
    wr(ZX_TM_TAB1_ADDR, ARENA_BASE + ZX_TAB1_OFFSET);
    wr(ZX_TM_TAB_LIMIT, 0x08000800u);
    wr(ZX_TM_BUF_START, ARENA_BASE);
    wr(ZX_TM_BUF_END, ARENA_BASE + ZX_BUF_POOL_SIZE);
    wr(ZX_TM_BUF_F0, ARENA_BASE + ZX_RX_OFFSET);
    wr(ZX_TM_CONFIG_START, 16);

    wr(ZX_DMA_BASE + 0x28u, 1);
    wr(ZX_DMA_BASE + 0x2cu, 1);
    wr(ZX_DMA_RX_IRQ_TIMER, 500u * 50u);
    wr(ZX_DMA_RX_IRQ_FRAMES, 64);
    wr(ZX_DMA_BASE + 0x04u, 0x7fu);
    wr(ZX_DMA_BASE + 0x20u, 32);
    wr(ZX_DMA_BASE + 0x24u, 32);
    wr(ZX_DMA_BASE + 0x388u, 0x00131217u);
    wr(ZX_TM_CTRL, rd(ZX_TM_CTRL) | (1u << 6));

    wr(ZX_BMU_CTRL, 0);
    wr(ZX_BMU_CFG1, 0x0104c040u);
    wr(ZX_BMU_CFG2, 0x0104c040u);
    wr(ZX_BMU_LIMIT1, ZX_NUM_BUFFERS / 32u - 1u);
    wr(ZX_BMU_LIMIT2, 15);
    wr(ZX_BMU_THRES1, ZX_NUM_BUFFERS << 16);
    wr(ZX_BMU_THRES2, 0x02000000u);
    wr(ZX_BMU_BUF_ALLOC, 0);
    wr(ZX_BMU_CTRL, 1);
    wr(0x3a00e0u, 17);

    for (i = 0; i < (int)(ZX_NUM_TX_DESC * ZX_DESC_SIZE); i++)
        tx_ring[i] = 0;
    for (i = 0; i < (int)(ZX_RX_QUEUES * ZX_RX_QUEUE_STRIDE); i++)
        rx_ring[i] = 0;
    tx_cur_idx = tx_pending = 0;
    bmu_alloc_pending = 0;
    bmu_free_slots = 0;
    for (i = 0; i < (int)ZX_RX_QUEUES; i++) {
        rx_cur_idx[i] = 0;
        rx_synced[i] = 0;
    }

    wr(ZX_DMA_AREA50, ARENA_BASE + ZX_AREA50_OFFSET);
    wr(ZX_DMA_TX_RING, ARENA_BASE + ZX_TX_OFFSET);
    wr(ZX_DMA_RING_CFG, 0x00400040u);
    (void)rd(ZX_DMA_TX_DONE);
    barrier();

    /* Switch core: same cold-boot bring-up as the ZWRT kernel driver
     * (411-net-zx279128s-eth.patch zx_hw_init).  ZX_SW_FWD_CTRL_ON is the
     * literal value 17 (0x11), not BIT(17): writing 0x20000 leaves the
     * switch RX path dead on a cold power cycle. */
    wr(ZX_SW_FWD_CTRL, 0x11u);
    wr(0x1c0048u, 0);
    {
        static const int p2sw[8] = {0, 1, 2, 3, 4, -1, 5, 6};
        for (i = 0; i < 8; i++)
            if (p2sw[i] >= 0)
                wr(ZX_SPA_PORT_EN((uint32_t)p2sw[i]), 1);
    }
    wr(ZX_SPA_UP_REG_PKT_EN, 0xffffffffu);
    wr(ZX_SPA_UP_REG_PKT_EN + 4u, 0xffffffffu);
    wr(ZX_SPA_DN_REG_PKT_EN, 0xffffffffu);
    wr(ZX_SPA_DN_REG_PKT_EN + 4u, 0xffffffffu);
    wr(ZX_SPA_TRAP_ETH_TYPE, (0x0800u << 16) | 0x86ddu);
    wr(ZX_SPA_TRAP_ETH_TYPE + 4u, (0x0806u << 16) | 0x8100u);
    wr(ZX_SPA_TRAP_PROTO, 0);
    /* CPU-only switch: no learning, empty VLAN 1, every bridge port may
     * egress to all others, and flush the source table. */
    wr(0x3881c0u, 0);
    wr(0x388014u, (4u << 22) | 1u);
    for (i = 0; i < 10000; i++) {
        if (rd(0x388018u) & 1u)
            break;
        bw_delay_us(1);
    }
    wr(0x38801cu, 0);
    for (i = 0; i < 5; i++)
        wr(0x3883c0u + 4u * (uint32_t)(i + 1),
           (~(1u << (i + 1))) & 0xffu);
    {
        uint32_t v = rd(0x388004u);
        wr(0x388004u, v | (0xffu << 8) | (1u << 16));
        bw_delay_us(1000);
        wr(0x388004u, v);
    }
    /* Keep TCP-ACK trapping on (matches kernel base mode). */
    wr(ZX_SPA_UP_REG_PKT_EN + 8u, rd(ZX_SPA_UP_REG_PKT_EN + 8u) | 0x10u);
    for (i = 0; i < ZX_NUM_PORTS; i++)
        wr(ZX_SW_PORT_FILTER((uint32_t)i),
           rd(ZX_SW_PORT_FILTER((uint32_t)i)) & ~(0x7u << 23));

    for (i = 0; i < 4; i++) {
        wr(ZX_MAC_PORT((uint32_t)i) + 0x000u, 0x00bbe000u);
        wr(ZX_MAC_PORT((uint32_t)i) + 0x008u, 0x80000001u);
        wr(ZX_MAC_PORT((uint32_t)i) + 0x004u, 0x0000fffeu);
        wr(ZX_MAC_PORT((uint32_t)i) + 0x0e0u, 0x00011200u);
        wr(ZX_MAC_PORT((uint32_t)i) + 0xd00u, 50);
        wr(ZX_MAC_PORT((uint32_t)i) + 0xd30u, 168);
        wr(ZX_MAC_PORT((uint32_t)i) + 0x070u, 0x00300002u);
        wr(ZX_MAC_PORT((uint32_t)i) + 0x0b4u, 0x4000u);
        wr(ZX_MAC_PORT((uint32_t)i) + 0xb00u, 0x0010ff11u);
        port_set_speed(i, 1000, 1);
        port_enable(i, 0);
    }

    /* Switch-to-CPU destination MAC trap (kernel zx_update_mac_tables):
     * without our MAC here, unicast frames addressed to bootweb are not
     * handed to MAC0 on a cold switch reset. */
    for (i = 0; i < 16; i++) {
        wr(ZX_SPA_ONU_MAC + (uint32_t)i * 8u, 0);
        wr(ZX_SPA_ONU_MAC + (uint32_t)i * 8u + 4u, 0);
    }
    for (i = 0; i < 2; i++) {
        uint32_t w0 = ((uint32_t)own_mac[2] << 24) |
                      ((uint32_t)own_mac[3] << 16) |
                      ((uint32_t)own_mac[4] << 8) | own_mac[5];
        uint32_t w1 = ((uint32_t)own_mac[0] << 8) | own_mac[1];
        wr(ZX_SPA_TRAP_DMAC + (uint32_t)i * 8u, w0);
        wr(ZX_SPA_TRAP_DMAC + (uint32_t)i * 8u + 4u, w1);
    }
    bw_printf("[eth] npp=%08x/%08x/%08x/%08x pf=%08x/%08x\n",
              rd(0x1c0000u), rd(0x1c0004u), rd(0x1c0008u), rd(0x1c000cu),
              rd(0x1c0060u), rd(0x1c0070u));
    return 0;
}

static int bmu_alloc_bp(void)
{
    uint32_t i, v;
    if (bmu_alloc_pending) {
        if (rd(ZX_BMU_BUF_ALLOC) & 1u) {
            st.bmu_fail++;
            return -1;
        }
        bmu_alloc_pending = 0;
        v = rd(ZX_BMU_BUF_ID);
        if (v & 0x80000000u)
            return (int)(v & 0xffffu);
    }
    v = rd(ZX_BMU_BUF_ALLOC);
    wr(ZX_BMU_BUF_ALLOC, v | 1u);
    for (i = 0; i < 100000u; i++) {
        v = rd(ZX_BMU_BUF_ALLOC);
        if (!(v & 3u))
            break;
        if ((i & 0xffu) == 0)
            bw_delay_us(1);
    }
    if (!(v & 3u)) {
        v = rd(ZX_BMU_BUF_ID);
        if (v & 0x80000000u)
            return (int)(v & 0xffffu);
    }
    bmu_alloc_pending = 1;
    st.bmu_fail++;
    return -1;
}

static int bmu_free_bp(uint16_t bp)
{
    uint32_t v = 0, i;
    if (!bmu_free_slots) {
        for (i = 0; i < 100000u; i++) {
            v = rd(ZX_BMU_FREE_STATUS);
            if (v & 0x1f8u)
                break;
            if ((i & 0xffu) == 0)
                bw_delay_us(1);
        }
        if (!(v & 0x1f8u)) {
            st.bmu_free_fail++;
            return -1;
        }
        bmu_free_slots = (v >> 3) & 0x3fu;
    }
    bmu_free_slots--;
    wr(ZX_BMU_BUF_FREE, bp);
    return 0;
}

static void rx_release(int q, int cls, uint32_t n)
{
    uint32_t i, v;
    if (!n)
        return;
    for (i = 0; i < 100000u; i++) {
        v = rd(ZX_RX_REL_CTRL);
        if (!(v & ZX_RX_REL_BUSY))
            break;
        if ((i & 0xffu) == 0)
            bw_delay_us(1);
    }
    if (v & ZX_RX_REL_BUSY) {
        st.rx_release_fail++;
        return;
    }
    wr(ZX_RX_REL_DATA, ((n & 0x3ffu) << 4) |
                        ((uint32_t)cls << 3) | ((uint32_t)q & 7u));
    wr(ZX_RX_REL_CTRL, ZX_RX_REL_BUSY);
}

static void tx_reclaim(void)
{
    uint32_t done = rd(ZX_DMA_TX_DONE) & 0xffffu;
    if (done > tx_pending)
        done = tx_pending;
    tx_pending -= done;
}

void bw_eth_set_rx_cb(bw_eth_rx_fn fn)
{
    rx_cb = fn;
}

static int send_one_port(int port, const uint8_t *frame, uint16_t len)
{
    int bp;
    uint8_t *dst;
    volatile uint32_t *desc;
    uint32_t tx_idx;

    if (!eth_ready)
        return -1;
    tx_reclaim();
    if (tx_pending >= ZX_TX_QUEUE_LIMIT)
        return -1;
    bp = bmu_alloc_bp();
    if (bp < 0 || bp >= (int)ZX_NUM_BUFFERS)
        return -1;
    dst = pool + (uint32_t)bp * ZX_BUF_SIZE + 16u;
    bw_memcpy(dst, frame, len);
    tx_idx = tx_cur_idx % ZX_NUM_TX_DESC;
    desc = (volatile uint32_t *)(tx_ring + tx_idx * ZX_DESC_SIZE);
    desc[0] = 0x80u | ((uint32_t)(40 + port) << 20);
    desc[1] = 0x10000u;
    desc[2] = 0x21000000u | (((uint32_t)len & 0x3fffu) << 9);
    desc[3] = 0x3u | (((uint32_t)len & 0x3fffu) << 2);
    ((volatile uint8_t *)desc)[7] = (uint8_t)((bp & 0x7f) << 1);
    ((volatile uint8_t *)desc)[8] = (uint8_t)(bp >> 7);
    barrier();
    wr(ZX_DMA_TX_START, 1);
    tx_cur_idx++;
    tx_pending++;
    st.tx_ok++;
    return 0;
}

int bw_eth_send(const void *frame, uint16_t len)
{
    uint8_t pad[1536];
    const uint8_t *f = (const uint8_t *)frame;
    uint16_t flen = len;
    const uint8_t *dstmac = f;
    int target = last_rx_port;
    int rc = -1;

    if (!frame || len < 14 || len > 1536)
        return -1;
    if (len < 60) {
        uint16_t i;
        for (i = 0; i < len; i++)
            pad[i] = f[i];
        for (; i < 60; i++)
            pad[i] = 0;
        f = pad;
        flen = 60;
    }
    dstmac = f;
    if ((dstmac[0] & 1u) != 0) {
        int ports[3] = {0, 1, 3};
        int i;
        rc = -1;
        for (i = 0; i < 3; i++) {
            int p = ports[i];
            int up = (p == 0) ? (BW_ETH_DEBUG_WAN && lan0_up) :
                     (p == 1 ? lan1_up : lan2_up);
            if (up > 0 && send_one_port(p, f, flen) == 0)
                rc = 0;
        }
        if (rc < 0) {
            if (BW_ETH_DEBUG_WAN && send_one_port(0, f, flen) == 0)
                rc = 0;
            if (send_one_port(1, f, flen) == 0)
                rc = 0;
            if (send_one_port(3, f, flen) == 0)
                rc = 0;
        }
        return rc;
    }
    if (target == 0 || target == 1 || target == 3)
        return send_one_port(target, f, flen);
    rc = send_one_port(1, f, flen);
    if (send_one_port(3, f, flen) == 0)
        rc = 0;
    if (BW_ETH_DEBUG_WAN && lan0_up > 0 && send_one_port(0, f, flen) == 0)
        rc = 0;
    return rc;
}

void bw_eth_poll(void)
{
    int q;
    if (!eth_ready)
        return;
    tx_reclaim();
    for (q = (int)ZX_RX_QUEUES - 1; q >= 0; q--) {
        uint32_t avail = rd(ZX_DMA_RX_QUEUE_CNT((uint32_t)q)) & 0xffffu;
        uint32_t rel0 = 0, rel1 = 0;

        while (avail) {
            uint32_t idx = rx_cur_idx[q] % ZX_NUM_RX_DESC;
            volatile uint8_t *desc = (volatile uint8_t *)
                (rx_ring + (uint32_t)q * ZX_RX_QUEUE_STRIDE + idx * ZX_DESC_SIZE);
            uint16_t bp = (uint16_t)((desc[7] >> 1) | ((uint16_t)desc[8] << 7));
            uint32_t w3 = *(volatile uint32_t *)(desc + 12);
            uint16_t len = (uint16_t)((w3 >> 2) & 0x3fffu);
            uint8_t b6 = desc[6];
            int port = (b6 >> 3) ? (int)((b6 >> 3) - 1u) : 0;

            if (bp >= ZX_NUM_BUFFERS || len < 14 || len > 1536) {
                if (rx_synced[q]) {
                    st.rx_bad++;
                    if (b6 & 1u) rel1++; else rel0++;
                    desc[0] = desc[1] = desc[2] = desc[3] = 0;
                    rx_cur_idx[q]++;
                    avail--;
                    if (bp && bp < ZX_NUM_BUFFERS)
                        bmu_free_bp(bp);
                    continue;
                }
                {
                    uint32_t scan, idx2, found = 0;
                    for (scan = 1; scan < ZX_NUM_RX_DESC; scan++) {
                        volatile uint8_t *d2;
                        uint16_t bp2, len2;
                        idx2 = (idx + scan) % ZX_NUM_RX_DESC;
                        d2 = (volatile uint8_t *)
                            (rx_ring + (uint32_t)q * ZX_RX_QUEUE_STRIDE + idx2 * ZX_DESC_SIZE);
                        bp2 = (uint16_t)((d2[7] >> 1) | ((uint16_t)d2[8] << 7));
                        {
                            uint32_t w = *(volatile uint32_t *)(d2 + 12);
                            len2 = (uint16_t)((w >> 2) & 0x3fffu);
                        }
                        if (bp2 < ZX_NUM_BUFFERS && len2 >= 14 && len2 <= 1536) {
                            found = 1;
                            break;
                        }
                    }
                    if (!found)
                        break;
                    rx_cur_idx[q] = idx2;
                    continue;
                }
            }
            rx_synced[q] = 1;
            if (!bp) {
                st.rx_drop++;
                if (b6 & 1u) rel1++; else rel0++;
                desc[0] = desc[1] = desc[2] = desc[3] = 0;
                rx_cur_idx[q]++;
                avail--;
                continue;
            }
            /* Ignore our own transmitted frames if they are looped back. */
            {
                uint8_t *frame = pool + (uint32_t)bp * ZX_BUF_SIZE + 16u;
                int is_own = (len >= 12 &&
                              frame[6] == own_mac[0] && frame[7] == own_mac[1] &&
                              frame[8] == own_mac[2] && frame[9] == own_mac[3] &&
                              frame[10] == own_mac[4] && frame[11] == own_mac[5]);
                if (is_own) {
                    st.rx_drop++;
                } else if (port == 1 || port == 3 ||
                           (BW_ETH_DEBUG_WAN && port == 0)) {
                    last_rx_port = port;
                    st.rx_ok++;
                    if (rx_cb)
                        rx_cb(frame, len);
                } else {
                    st.rx_drop++;
                }
            }
            if (b6 & 1u) rel1++; else rel0++;
            desc[0] = desc[1] = desc[2] = desc[3] = 0;
            rx_cur_idx[q]++;
            avail--;
            bmu_free_bp(bp);
            barrier();
        }
        if (rel0)
            rx_release(q, 0, rel0);
        if (rel1)
            rx_release(q, 1, rel1);
    }
    maybe_scan_links();
}

static int phy_speed(int phy, int *full)
{
    int lpa = bw_mdio_read(phy, 5);
    int g = bw_mdio_read(phy, 10);
    *full = 1;
    if (g >= 0 && (g & 0x0800))
        return 1000; /* link partner 1000FD */
    if (lpa >= 0) {
        if (lpa & 0x0100)
            return 100; /* 100FD */
        if (lpa & 0x0080) {
            *full = 0;
            return 100; /* 100HD */
        }
        if (lpa & 0x0040)
            return 10;
        if (lpa & 0x0020) {
            *full = 0;
            return 10;
        }
    }
    return 1000;
}

static void update_port_link(int port, int phy, int *upflag)
{
    int bmsr = bw_mdio_read(phy, 1);
    int up = (bmsr >= 0 && (bmsr & 0x0004)) ? 1 : 0;
    if (up != *upflag) {
        *upflag = up;
        const char *name = port == 1 ? "LAN1" : (port == 3 ? "LAN2" : "WAN");
        if (up) {
            int full = 1;
            int speed = phy_speed(phy, &full);
            port_set_speed(port, speed, full);
            port_enable(port, 1);
            bw_printf("[eth] %s link up (%d%s)\n", name, speed,
                      full ? "FD" : "HD");
        } else {
            port_enable(port, 0);
            bw_printf("[eth] %s link down\n", name);
        }
    } else if (up) {
        port_enable(port, 1);
    }
}

static uint64_t last_link_check;
static void maybe_scan_links(void)
{
    uint64_t now = bw_time_ms();
    if (now - last_link_check < 300)
        return;
    last_link_check = now;
    if (BW_ETH_DEBUG_WAN)
        update_port_link(0, 10, &lan0_up);
    update_port_link(1, 11, &lan1_up);
    update_port_link(3, 13, &lan2_up);
}

int bw_eth_link_up_mask(void)
{
    int m = 0;
    if (bw_mdio_read(10, 1) & 4)
        m |= 4;
    if (bw_mdio_read(11, 1) & 4)
        m |= 1;
    if (bw_mdio_read(13, 1) & 4)
        m |= 2;
    return m;
}

void bw_eth_stats(void)
{
    bw_printf("[eth] tx_ok=%u tx_drop=%u rx_ok=%u rx_bad=%u rx_drop=%u "
              "bmu_fail=%u bmu_free_fail=%u rel_fail=%u last_port=%d"
              " lan1=%d lan2=%d\n",
              st.tx_ok, st.tx_drop, st.rx_ok, st.rx_bad, st.rx_drop,
              st.bmu_fail, st.bmu_free_fail, st.rx_release_fail, last_rx_port,
              lan1_up, lan2_up);
}

void bw_eth_debug(void)
{
    int i;
    uint32_t qc[ZX_RX_QUEUES];

    bw_printf("[dbg] dma_ctrl=%08x tm_ctrl=%08x int_st=%08x int_msk=%08x bmu_ctrl=%08x alloc=%08x free=%08x\n",
              rd(ZX_DMA_CTRL), rd(ZX_TM_CTRL), rd(ZX_TM_INT_STATUS),
              rd(ZX_TM_INT_MASK), rd(ZX_BMU_CTRL), rd(ZX_BMU_BUF_ALLOC),
              rd(ZX_BMU_FREE_STATUS));
    bw_printf("[dbg] dma+04=%x +08=%x +28=%x +2c=%x +30=%x +34=%x +38=%x\n",
              rd(ZX_DMA_BASE + 0x04u), rd(ZX_DMA_BASE + 0x08u),
              rd(ZX_DMA_BASE + 0x28u), rd(ZX_DMA_BASE + 0x2cu),
              rd(ZX_DMA_BASE + 0x30u), rd(ZX_DMA_BASE + 0x34u),
              rd(ZX_DMA_BASE + 0x38u));
    bw_printf("[dbg] bmu+10=%x +14=%x +40=%x +44=%x +48=%x +4c=%x +50=%x +54=%x +58=%x +5c=%x\n",
              rd(ZX_BMU_BASE + 0x10u), rd(ZX_BMU_BASE + 0x14u),
              rd(ZX_BMU_BASE + 0x40u), rd(ZX_BMU_BASE + 0x44u),
              rd(ZX_BMU_BASE + 0x48u), rd(ZX_BMU_BASE + 0x4cu),
              rd(ZX_BMU_BASE + 0x50u), rd(ZX_BMU_BASE + 0x54u),
              rd(ZX_BMU_BASE + 0x58u), rd(ZX_BMU_BASE + 0x5cu));
    bw_printf("[dbg] sbrg 04=%x 08=%x 1c0=%x 1c4=%x 2c0=%x 300=%x 304=%x 340=%x 344=%x 380=%x 63c=%x\n",
              rd(0x388004u), rd(0x388008u), rd(0x3881c0u), rd(0x3881c4u),
              rd(0x3882c0u), rd(0x388300u), rd(0x388304u), rd(0x388340u),
              rd(0x388344u), rd(0x388380u), rd(0x38863cu));
    bw_printf("[dbg] sbrg egress=%x/%x/%x/%x/%x dmac=%x/%x/%x/%x up12=%x dn12=%x\n",
              rd(0x3883c4u), rd(0x3883c8u), rd(0x3883ccu),
              rd(0x3883d0u), rd(0x3883d4u),
              rd(ZX_SPA_TRAP_DMAC), rd(ZX_SPA_TRAP_DMAC + 4u),
              rd(ZX_SPA_TRAP_DMAC + 8u), rd(ZX_SPA_TRAP_DMAC + 12u),
              rd(ZX_SPA_UP_REG_PKT_EN + 12u),
              rd(ZX_SPA_DN_REG_PKT_EN + 12u));
    bw_printf("[dbg] ring_cfg=%08x tx_ring=%08x area50=%08x tx_cur=%u tx_pend=%u tx_done=%x\n",
              rd(ZX_DMA_RING_CFG), rd(ZX_DMA_TX_RING), rd(ZX_DMA_AREA50),
              tx_cur_idx, tx_pending, rd(ZX_DMA_TX_DONE));
    for (i = 0; i < (int)ZX_RX_QUEUES; i++)
        qc[i] = rd(ZX_DMA_RX_QUEUE_CNT((uint32_t)i));
    bw_printf("[dbg] rxcnt=%08x %08x %08x %08x %08x %08x %08x %08x\n",
              qc[0], qc[1], qc[2], qc[3], qc[4], qc[5], qc[6], qc[7]);
    bw_printf("[dbg] rxidx=%u %u %u %u %u %u %u %u sync=%u%u%u%u%u%u%u%u\n",
              rx_cur_idx[0], rx_cur_idx[1], rx_cur_idx[2], rx_cur_idx[3],
              rx_cur_idx[4], rx_cur_idx[5], rx_cur_idx[6], rx_cur_idx[7],
              rx_synced[0], rx_synced[1], rx_synced[2], rx_synced[3],
              rx_synced[4], rx_synced[5], rx_synced[6], rx_synced[7]);
    bw_printf("[dbg] sw_fwd=%08x trap_eth=%08x/%08x port_en=%x/%x/%x/%x/%x/%x/%x mac0_ctrl=%08x\n",
              rd(ZX_SW_FWD_CTRL), rd(ZX_SPA_TRAP_ETH_TYPE),
              rd(ZX_SPA_TRAP_ETH_TYPE + 4u),
              rd(ZX_SPA_PORT_EN(0)), rd(ZX_SPA_PORT_EN(1)),
              rd(ZX_SPA_PORT_EN(2)), rd(ZX_SPA_PORT_EN(3)),
              rd(ZX_SPA_PORT_EN(4)), rd(ZX_SPA_PORT_EN(5)),
              rd(ZX_SPA_PORT_EN(6)), rd(ZX_MAC_PORT(0) + 0x0u));
    bw_printf("[dbg] trap_proto=%08x up=%08x/%08x/%08x dn=%08x/%08x/%08x glb=%08x/%08x/%08x\n",
              rd(ZX_SPA_TRAP_PROTO), rd(ZX_SPA_UP_REG_PKT_EN),
              rd(ZX_SPA_UP_REG_PKT_EN + 4u), rd(ZX_SPA_UP_REG_PKT_EN + 8u),
              rd(ZX_SPA_DN_REG_PKT_EN), rd(ZX_SPA_DN_REG_PKT_EN + 4u),
              rd(ZX_SPA_DN_REG_PKT_EN + 8u), rd(ZX_GLB_RESET),
              rd(ZX_GLB_CLK_CTRL), rd(ZX_GLB_PORT_CLK_EN));
    bw_printf("[dbg] mac0 txfr=%u txoct=%x rxuc=%u rxmc=%u rxbc=%u rxo=%x phy10 bmsr=%04x lpa=%04x g=%04x\n",
              rd(ZX_MAC_PORT(0) + 0x768u), rd(ZX_MAC_PORT(0) + 0x764u),
              rd(ZX_MAC_PORT(0) + 0x7c4u), rd(ZX_MAC_PORT(0) + 0x790u),
              rd(ZX_MAC_PORT(0) + 0x78cu), rd(ZX_MAC_PORT(0) + 0x784u),
              (unsigned)bw_mdio_read(10, 1), (unsigned)bw_mdio_read(10, 5),
              (unsigned)bw_mdio_read(10, 10));
    for (i = 0; i < 8; i++) {
        const volatile uint32_t *d = (const volatile uint32_t *)
            (rx_ring + (uint32_t)i * ZX_RX_QUEUE_STRIDE +
             (rx_cur_idx[i] % ZX_NUM_RX_DESC) * ZX_DESC_SIZE);
        bw_printf("[dbg] rxq%d@%u desc=%08x %08x %08x %08x\n", i,
                  rx_cur_idx[i] % ZX_NUM_RX_DESC,
                  d[0], d[1], d[2], d[3]);
    }
}

static void bw_eth_pre_dump(void)
{
    uint32_t sctlr;
    int i;
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(sctlr));
    bw_printf("[pre] sctlr=%08x reset=%08x clk=%08x/%08x\n",
              sctlr, rd(ZX_GLB_RESET), rd(ZX_GLB_CLK_CTRL),
              rd(ZX_GLB_PORT_CLK_EN));
    bw_printf("[pre] tm_ctrl=%08x cfg_start=%x tab0=%08x tab1=%08x buf=%08x/%08x f0=%08x limit=%x\n",
              rd(ZX_TM_CTRL), rd(ZX_TM_CONFIG_START), rd(ZX_TM_TAB0_ADDR),
              rd(ZX_TM_TAB1_ADDR), rd(ZX_TM_BUF_START), rd(ZX_TM_BUF_END),
              rd(ZX_TM_BUF_F0), rd(ZX_TM_TAB_LIMIT));
    bw_printf("[pre] dma ctrl=%08x ring=%08x txring=%08x area50=%08x txdone=%x int=%08x/%08x\n",
              rd(ZX_DMA_CTRL), rd(ZX_DMA_RING_CFG), rd(ZX_DMA_TX_RING),
              rd(ZX_DMA_AREA50), rd(ZX_DMA_TX_DONE), rd(ZX_TM_INT_STATUS),
              rd(ZX_TM_INT_MASK));
    bw_printf("[pre] dma 28=%x 2c=%x 04=%x 20=%x 24=%x 388=%x\n",
              rd(ZX_DMA_BASE + 0x28u), rd(ZX_DMA_BASE + 0x2cu),
              rd(ZX_DMA_BASE + 0x04u), rd(ZX_DMA_BASE + 0x20u),
              rd(ZX_DMA_BASE + 0x24u), rd(ZX_DMA_BASE + 0x388u));
    bw_printf("[pre] bmu ctrl=%08x cfg=%08x/%08x lim=%x/%x thr=%08x/%08x\n",
              rd(ZX_BMU_CTRL), rd(ZX_BMU_CFG1), rd(ZX_BMU_CFG2),
              rd(ZX_BMU_LIMIT1), rd(ZX_BMU_LIMIT2), rd(ZX_BMU_THRES1),
              rd(ZX_BMU_THRES2));
    bw_printf("[pre] sw_fwd=%08x trap_eth=%08x/%08x trap_proto=%08x up=%08x/%08x/%08x dn=%08x/%08x/%08x\n",
              rd(ZX_SW_FWD_CTRL), rd(ZX_SPA_TRAP_ETH_TYPE),
              rd(ZX_SPA_TRAP_ETH_TYPE + 4u), rd(ZX_SPA_TRAP_PROTO),
              rd(ZX_SPA_UP_REG_PKT_EN), rd(ZX_SPA_UP_REG_PKT_EN + 4u),
              rd(ZX_SPA_UP_REG_PKT_EN + 8u), rd(ZX_SPA_DN_REG_PKT_EN),
              rd(ZX_SPA_DN_REG_PKT_EN + 4u), rd(ZX_SPA_DN_REG_PKT_EN + 8u));
    bw_printf("[pre] port_en=%x/%x/%x/%x/%x/%x/%x dmac0=%08x/%08x dmac1=%08x/%08x\n",
              rd(ZX_SPA_PORT_EN(0)), rd(ZX_SPA_PORT_EN(1)),
              rd(ZX_SPA_PORT_EN(2)), rd(ZX_SPA_PORT_EN(3)),
              rd(ZX_SPA_PORT_EN(4)), rd(ZX_SPA_PORT_EN(5)),
              rd(ZX_SPA_PORT_EN(6)), rd(ZX_SPA_TRAP_DMAC),
              rd(ZX_SPA_TRAP_DMAC + 4u), rd(ZX_SPA_TRAP_DMAC + 8u),
              rd(ZX_SPA_TRAP_DMAC + 12u));
    for (i = 0; i < 4; i++)
        bw_printf("[pre] mac%d ctrl=%08x txfr=%u rxuc=%u rxmc=%u rxbc=%u\n",
                  i, rd(ZX_MAC_PORT((uint32_t)i)),
                  rd(ZX_MAC_PORT((uint32_t)i) + 0x768u),
                  rd(ZX_MAC_PORT((uint32_t)i) + 0x7c4u),
                  rd(ZX_MAC_PORT((uint32_t)i) + 0x790u),
                  rd(ZX_MAC_PORT((uint32_t)i) + 0x78cu));
    for (i = 0; i < 8; i++)
        bw_printf("[pre] rxcnt%d=%08x\n", i,
                  rd(ZX_DMA_RX_QUEUE_CNT((uint32_t)i)));
    bw_printf("[pre] npp=%08x/%08x/%08x/%08x pf=%08x/%08x\n",
              rd(0x1c0000u), rd(0x1c0004u), rd(0x1c0008u), rd(0x1c000cu),
              rd(0x1c0060u), rd(0x1c0070u));
}

int bw_eth_init(const uint8_t mac[6])
{
    int i;
    static const int phys[3] = {10, 11, 13};

    if (eth_ready)
        return 0;
    bw_eth_pre_dump();
    for (i = 0; i < 6; i++)
        own_mac[i] = mac[i];
    if (bw_mdio_init()) {
        bw_puts("[eth] mdio init failed\n");
        return -1;
    }
    for (i = 0; i < 3; i++) {
        int id1 = bw_mdio_read(phys[i], 2);
        int id2 = bw_mdio_read(phys[i], 3);
        int bmcr = bw_mdio_read(phys[i], 0);
        int bmsr = bw_mdio_read(phys[i], 1);
        bw_printf("[eth] phy %d id=%04x:%04x bmcr=%04x bmsr=%04x\n",
                  phys[i], (unsigned)(id1 & 0xffff), (unsigned)(id2 & 0xffff),
                  (unsigned)(bmcr & 0xffff), (unsigned)(bmsr & 0xffff));
    }
    bw_phy_bringup(10);
    bw_phy_bringup(11);
    bw_phy_bringup(13);

    if (hw_init()) {
        bw_puts("[eth] hw init failed\n");
        return -1;
    }
    eth_ready = 1;
    lan0_up = -1;
    lan1_up = -1;
    lan2_up = -1;
    last_link_check = 0;
    dma_enable(1);
    wr(ZX_TM_INT_MASK, ~0x3u);
    maybe_scan_links();
    bw_printf("[eth] init ok mac=%02x:%02x:%02x:%02x:%02x:%02x link_mask=%d\n",
              mac[0], mac[1], mac[2], mac[3], mac[4], mac[5],
              bw_eth_link_up_mask());
    return 0;
}