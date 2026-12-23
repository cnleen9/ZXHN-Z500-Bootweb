/* SPDX-License-Identifier: GPL-2.0-only */
/* Polled ZTE UART011 console: DR=+0x04, FR=+0x14, TXFF=bit5. */
#include "bw_console.h"
#include "bw_util.h"

#define UART_BASE 0x94404000u
#define UART_DR   0x04u
#define UART_FR   0x14u
#define UART_RXFE 0x10u
#define UART_TXFF 0x20u

static inline uint32_t reg_read(uint32_t off)
{
    return *(volatile uint32_t *)(uintptr_t)(UART_BASE + off);
}

static inline void reg_write(uint32_t off, uint32_t val)
{
    *(volatile uint32_t *)(uintptr_t)(UART_BASE + off) = val;
}

int bw_getc_nonblock(void)
{
    if (reg_read(UART_FR) & UART_RXFE)
        return -1;
    return (int)(reg_read(UART_DR) & 0xffu);
}

void bw_putc(char c)
{
    uint32_t spin = 200000u;
    while ((reg_read(UART_FR) & UART_TXFF) && spin--)
        ;
    reg_write(UART_DR, (uint32_t)(uint8_t)c);
}

void bw_puts(const char *s)
{
    if (!s)
        return;
    while (*s) {
        if (*s == '\n')
            bw_putc('\r');
        bw_putc(*s++);
    }
}

void bw_put_hex(uint32_t v)
{
    static const char hex[] = "0123456789abcdef";
    int shift;
    bw_puts("0x");
    for (shift = 28; shift >= 0; shift -= 4)
        bw_putc(hex[(v >> shift) & 0xfu]);
}

void bw_put_dec(uint32_t v)
{
    char buf[11];
    int n = 0;
    if (!v) {
        bw_putc('0');
        return;
    }
    while (v && n < 10) {
        buf[n++] = (char)('0' + (v % 10u));
        v /= 10u;
    }
    while (n--)
        bw_putc(buf[n]);
}

void bw_printf(const char *fmt, ...)
{
    /* Small formatter: %s %c %x %X %u %d %%. No floating point. */
    __builtin_va_list ap;
    __builtin_va_start(ap, fmt);
    while (*fmt) {
        if (*fmt != '%') {
            if (*fmt == '\n')
                bw_putc('\r');
            bw_putc(*fmt++);
            continue;
        }
        fmt++;
        if (*fmt == '%') {
            bw_putc('%');
            fmt++;
            continue;
        }
        int zero_pad = 0;
        uint32_t width = 0;
        if (*fmt == '0') {
            zero_pad = 1;
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10u + (uint32_t)(*fmt - '0');
            fmt++;
        }
        (void)zero_pad;
        if (*fmt == 's') {
            bw_puts(__builtin_va_arg(ap, const char *));
        } else if (*fmt == 'c') {
            bw_putc((char)__builtin_va_arg(ap, int));
        } else if (*fmt == 'x' || *fmt == 'X') {
            uint32_t v = __builtin_va_arg(ap, uint32_t);
            static const char lo[] = "0123456789abcdef";
            static const char up[] = "0123456789ABCDEF";
            const char *h = (*fmt == 'X') ? up : lo;
            char b[9];
            int digits = (width && width <= 8u) ? (int)width : 8;
            int i;
            for (i = 0; i < digits; i++)
                b[digits - 1 - i] = h[(v >> (i * 4)) & 0xfu];
            b[digits] = 0;
            bw_puts(b);
        } else if (*fmt == 'u') {
            bw_put_dec(__builtin_va_arg(ap, uint32_t));
        } else if (*fmt == 'd') {
            int32_t v = __builtin_va_arg(ap, int32_t);
            if (v < 0) {
                bw_putc('-');
                bw_put_dec((uint32_t)(-v));
            } else {
                bw_put_dec((uint32_t)v);
            }
        } else {
            bw_putc('%');
            bw_putc(*fmt);
        }
        fmt++;
    }
    __builtin_va_end(ap);
}