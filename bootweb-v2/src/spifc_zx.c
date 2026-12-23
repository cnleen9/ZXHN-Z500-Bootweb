/* SPDX-License-Identifier: GPL-2.0-only */
/* Native ZTE zx-qspi (spifc @ 0x94406000) PIO driver.
 *
 * Register model follows the mainline zx-qspi driver (drivers/spi/spi-zx.c)
 * and was verified on ZX279128S / W25N01GV. This file deliberately does not
 * touch U-Boot memory or its SPI command table. */
#include "bw_board.h"
#include "bw_nand.h"
#include "bw_util.h"

#define SPIFC_BASE 0x94406000u
#define TOPCRM_CLK_SEL 0x9400000cu
#define TOPCRM_LSP_HS_CLK (1u << 20)
#define REG_VER        0x00u
#define REG_START      0x04u
#define REG_EN         0x08u
#define REG_CTRL0      0x0cu
#define REG_CTRL1      0x10u
#define REG_CTRL2      0x14u
#define REG_BYTE_NUM   0x18u
#define REG_ADDR       0x1cu
#define REG_INS        0x20u
#define REG_TIMING     0x24u
#define REG_INT_EN     0x28u
#define REG_INT_RAW    0x2cu
#define REG_INT_CLR    0x30u
#define REG_SW         0x34u
#define REG_DATA       0x38u

#define START_GO       (1u << 0)
#define EN_ENABLE      (1u << 0)
#define EN_BACK        (1u << 1)

#define CTRL0_SCLK_PAUSE_EN   (1u << 16)
#define CTRL0_TXFIFO_CLR      (1u << 15)
#define CTRL0_RXFIFO_CLR      (1u << 14)
#define CTRL0_TXFIFO_THRES    (1u << 10)
#define CTRL0_RXFIFO_THRES    (1u << 6)
#define CTRL0_TX_DMA_EN       (1u << 5)
#define CTRL0_RX_DMA_EN       (1u << 4)

#define CTRL1_ADDR_TX_EN      (1u << 4)
#define CTRL1_DUMMY_TX_EN     (1u << 2)
#define CTRL1_READ_DATA_EN    (1u << 1)
#define CTRL1_WRITE_DATA_EN   (1u << 0)

#define CTRL2_DUMMY_SHIFT     12u
#define CTRL2_ADDR_BYTE_SHIFT 5u
#define CTRL2_ADDR_MULTI_EN   (1u << 4)
#define CTRL2_DATA_MULTI_EN   (1u << 2)
#define CTRL2_TRANS_MOD       (1u << 0)

#define INT_CMD_END           (1u << 0)
#define INT_FMT_ERR           (1u << 1)
#define INT_ALL_MASK          0xffu

#define SW_TX_CNT_MASK        0x001f0000u
#define SW_RX_CNT_MASK        0x00001f00u

#define SPIFC_WAIT_POLLS      2000000u

static inline uint32_t reg_read(uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(SPIFC_BASE + off);
}

static inline void reg_write(uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(uintptr_t)(SPIFC_BASE + off) = val;
}

uint32_t bw_spifc_read_reg(uint32_t off)
{
    return reg_read(off);
}

static int wait_en_back(void)
{
    uint32_t i;
    for (i = 0; i < SPIFC_WAIT_POLLS; i++) {
        if (reg_read(REG_EN) & EN_BACK)
            return 0;
    }
    return -1;
}

int bw_spifc_init(void)
{
    volatile uint32_t *clksel;
    uint32_t v;

    /* Stock U-Boot selects the 4x LSP/SPI clock via TOPCRM_CLK_SEL bit20
     * before jumping to its payload (go path reads 0x00517800, cold boot
     * from shim reads 0x00417800).  Without this bit the SPI clock tops
     * out around 12.5 MHz instead of ~50 MHz. */
    clksel = (volatile uint32_t *)(uintptr_t)TOPCRM_CLK_SEL;
    *clksel = *clksel | TOPCRM_LSP_HS_CLK;
    __asm__ volatile("dsb sy" ::: "memory");

    reg_write(REG_EN, EN_ENABLE);
    if (wait_en_back())
        return -1;

    reg_write(REG_CTRL0, CTRL0_SCLK_PAUSE_EN);
    reg_write(REG_INT_EN, 0);

    /* Ensure non-zero sampling point (bits 17:16), as the Linux driver does. */
    v = reg_read(REG_TIMING);
    if ((v & 0x00030000u) == 0u) {
        v |= 0x00010000u;
        reg_write(REG_TIMING, v);
    }

    /* Disable DMA and clear FIFOs. */
    v = reg_read(REG_CTRL0);
    v &= ~(CTRL0_TX_DMA_EN | CTRL0_RX_DMA_EN);
    v |= CTRL0_TXFIFO_CLR | CTRL0_RXFIFO_CLR;
    reg_write(REG_CTRL0, v);
    return 0;
}

static int wait_fifo_rx(uint32_t words_wanted, uint32_t *avail)
{
    uint32_t i;
    for (i = 0; i < SPIFC_WAIT_POLLS; i++) {
        uint32_t sw = reg_read(REG_SW);
        uint32_t n = (sw & SW_RX_CNT_MASK) >> 8;
        if (n) {
            *avail = n < words_wanted ? n : words_wanted;
            return 0;
        }
    }
    return -1;
}

static int wait_fifo_tx(uint32_t words_left, uint32_t *avail)
{
    uint32_t i;
    for (i = 0; i < SPIFC_WAIT_POLLS; i++) {
        uint32_t sw = reg_read(REG_SW);
        uint32_t n = (sw & SW_TX_CNT_MASK) >> 16;
        if (n) {
            *avail = n < words_left ? n : words_left;
            return 0;
        }
    }
    return -1;
}

typedef uint32_t __attribute__((may_alias)) bw_spi_u32;

static int fifo_read(uint8_t *dst, uint32_t len)
{
    uint32_t words = (len + 3u) >> 2;
    uint32_t done = 0;
    int aligned = (((uintptr_t)dst & 3u) == 0u) && ((len & 3u) == 0u);

    while (done < words) {
        uint32_t n = 0, i;
        if (wait_fifo_rx(words - done, &n))
            return -1;
        if (aligned) {
            bw_spi_u32 *d32 = (bw_spi_u32 *)(void *)dst;
            for (i = 0; i < n; i++)
                d32[done + i] = reg_read(REG_DATA);
        } else {
            for (i = 0; i < n; i++) {
                uint32_t w = reg_read(REG_DATA);
                uint32_t base = (done + i) << 2;
                uint32_t k;
                for (k = 0; k < 4u && base + k < len; k++)
                    dst[base + k] = (uint8_t)(w >> (k * 8u));
            }
        }
        done += n;
    }
    return 0;
}

static int fifo_write(const uint8_t *src, uint32_t len)
{
    uint32_t words = (len + 3u) >> 2;
    uint32_t done = 0;
    while (done < words) {
        uint32_t n = 0, i;
        if (wait_fifo_tx(words - done, &n))
            return -1;
        for (i = 0; i < n; i++) {
            uint32_t base = (done + i) << 2;
            uint32_t w = 0, k;
            for (k = 0; k < 4u && base + k < len; k++)
                w |= (uint32_t)src[base + k] << (k * 8u);
            reg_write(REG_DATA, w);
        }
        done += n;
    }
    return 0;
}

/* Generic single-line SPI memory op. addr_len is 0/1/2/3/4 bytes; dummy is
 * number of dummy bytes (0 or 1 for W25N01GV READ FROM CACHE); dir: 0 none,
 * 1 read into in, 2 write from out. */
int bw_spifc_op(uint8_t opcode, uint32_t addr, uint8_t addr_len,
                uint8_t dummy, int dir, uint8_t *in, const uint8_t *out,
                uint32_t len, int quad)
{
    uint32_t ctrl0, ctrl1 = 0, ctrl2 = 0;
    uint32_t i;

    ctrl0 = reg_read(REG_CTRL0);
    ctrl0 &= ~(CTRL0_TX_DMA_EN | CTRL0_RX_DMA_EN);
    ctrl0 |= CTRL0_TXFIFO_CLR | CTRL0_RXFIFO_CLR |
             CTRL0_TXFIFO_THRES | CTRL0_RXFIFO_THRES;

    if (addr_len) {
        ctrl1 |= CTRL1_ADDR_TX_EN;
        ctrl2 |= (uint32_t)(addr_len - 1u) << CTRL2_ADDR_BYTE_SHIFT;
    }
    if (dummy) {
        ctrl1 |= CTRL1_DUMMY_TX_EN;
        ctrl2 |= (uint32_t)(dummy & 0xfu) << CTRL2_DUMMY_SHIFT;
    }
    if (len && dir == 1)
        ctrl1 |= CTRL1_READ_DATA_EN;
    else if (len && dir == 2)
        ctrl1 |= CTRL1_WRITE_DATA_EN;
    if (len && quad)
        ctrl2 |= CTRL2_DATA_MULTI_EN | CTRL2_TRANS_MOD;

    reg_write(REG_CTRL0, ctrl0);
    reg_write(REG_CTRL1, ctrl1);
    reg_write(REG_CTRL2, ctrl2);
    reg_write(REG_INT_CLR, INT_ALL_MASK);

    if (len)
        reg_write(REG_BYTE_NUM, len - 1u);
    if (addr_len)
        reg_write(REG_ADDR, addr);
    reg_write(REG_INS, (uint32_t)opcode);
    reg_write(REG_START, START_GO);

    if (len) {
        int rc;
        if (dir == 1)
            rc = fifo_read(in, len);
        else if (dir == 2)
            rc = fifo_write(out, len);
        else
            return -1;
        if (rc)
            return -3;
    }

    for (i = 0; i < SPIFC_WAIT_POLLS; i++) {
        uint32_t raw = reg_read(REG_INT_RAW);
        if (raw & INT_CMD_END) {
            if (raw & INT_FMT_ERR)
                return -2;
            return 0;
        }
        if (raw & INT_FMT_ERR)
            return -2;
    }
    return -1;
}