/* SPDX-License-Identifier: GPL-2.0-only */
/* ZXHN Z500 status LED: blue = GPIO0 line 12, active low. */
#include "bw_led.h"
#include "bw_time.h"

#define LSP0_CRM_BASE     0x94400000u
#define LSP0_CRM_GPIO_CLK 0x1cu
#define GPIO0_BASE        0x94407000u
#define GPIO_DIR          0x00u
#define GPIO_SET          0x18u   /* write 1: drive high */
#define GPIO_CLEAR        0x1cu   /* write 1: drive low */
#define BLUE_BIT          (1u << 12)
#define BLINK_PERIOD_MS   200u

static volatile uint32_t *const gpio_dir =
    (volatile uint32_t *)(uintptr_t)(GPIO0_BASE + GPIO_DIR);
static volatile uint32_t *const gpio_set =
    (volatile uint32_t *)(uintptr_t)(GPIO0_BASE + GPIO_SET);
static volatile uint32_t *const gpio_clear =
    (volatile uint32_t *)(uintptr_t)(GPIO0_BASE + GPIO_CLEAR);

static int g_led_blinking;
static int g_led_on;
static uint64_t g_led_next;

static void blue_on(void)
{
    *gpio_clear = BLUE_BIT;
    __asm__ volatile("dsb" ::: "memory");
    g_led_on = 1;
}

static void blue_off(void)
{
    *gpio_set = BLUE_BIT;
    __asm__ volatile("dsb" ::: "memory");
    g_led_on = 0;
}

void bw_led_init(void)
{
    volatile uint32_t *clk =
        (volatile uint32_t *)(uintptr_t)(LSP0_CRM_BASE + LSP0_CRM_GPIO_CLK);

    *clk = *clk | 1u;
    __asm__ volatile("dsb sy" ::: "memory");
    /* Keep the other GPIO0 lines untouched; only make line 12 an output. */
    *gpio_dir = *gpio_dir | BLUE_BIT;
    __asm__ volatile("dsb sy" ::: "memory");
    blue_off();
}

void bw_led_blink_start(void)
{
    g_led_blinking = 1;
    g_led_next = bw_time_ms() + BLINK_PERIOD_MS;
    blue_on();
}

void bw_led_boot_ok(void)
{
    g_led_blinking = 0;
    blue_on();   /* active low: drive low = solid blue */
}

void bw_led_poll(void)
{
    uint64_t now;

    if (!g_led_blinking)
        return;
    now = bw_time_ms();
    if (now < g_led_next)
        return;
    g_led_next = now + BLINK_PERIOD_MS;
    if (g_led_on)
        blue_off();
    else
        blue_on();
}