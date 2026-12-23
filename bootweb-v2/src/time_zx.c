/* SPDX-License-Identifier: GPL-2.0-only */
/* Cortex-A9 global timer (PERIPHBASE 0x800000) and simple helpers. */
#include "bw_time.h"
#include "bw_led.h"

#define GT_BASE        0x800200u
#define GT_COUNTER0    0x00u
#define GT_COUNTER1    0x04u
#define GT_CONTROL     0x08u
#define GT_CONTROL_EN  0x1u

/* The ZX279128S global timer runs at 500 MHz (measured by comparing the
 * counter with wall time on the board), not 250 MHz as previously assumed.
 * With 250 the delays and ms timestamps were only half the intended length. */
#define GT_TICKS_PER_MS 500000ull
#define GT_TICKS_PER_US 500ull

static inline uint32_t r32(uint32_t a)
{
    return *(volatile uint32_t *)(uintptr_t)a;
}

static inline void w32(uint32_t a, uint32_t v)
{
    *(volatile uint32_t *)(uintptr_t)a = v;
}

void bw_gt_init(void)
{
    uint32_t c = r32(GT_BASE + GT_CONTROL);
    /* Enable free-running counter, no comparator/IRQ, prescaler 0. */
    c &= ~0x0000ff00u;
    c |= GT_CONTROL_EN;
    c &= ~(0x2u | 0x4u | 0x8u);
    w32(GT_BASE + GT_CONTROL, c);
    __asm__ volatile("dsb" ::: "memory");
}

uint64_t bw_gt_counter(void)
{
    uint32_t hi, lo, hi2;
    do {
        hi = r32(GT_BASE + GT_COUNTER1);
        lo = r32(GT_BASE + GT_COUNTER0);
        hi2 = r32(GT_BASE + GT_COUNTER1);
    } while (hi != hi2);
    return ((uint64_t)hi << 32) | lo;
}

uint64_t bw_time_ms(void)
{
    return bw_gt_counter() / GT_TICKS_PER_MS;
}

void bw_delay_us(uint32_t us)
{
    uint64_t start = bw_gt_counter();
    uint64_t delta = (uint64_t)us * GT_TICKS_PER_US;
    while (bw_gt_counter() - start < delta) {
        bw_led_poll();
        __asm__ volatile("" ::: "memory");
    }
}

uint32_t bw_rand32(void)
{
    static uint32_t s;
    uint64_t t;
    if (!s) {
        t = bw_gt_counter();
        s = (uint32_t)(t ^ (t >> 32) ^ 0xa5c3f19du);
    }
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}