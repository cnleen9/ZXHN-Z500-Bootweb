/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_CONSOLE_H
#define BW_CONSOLE_H

#include <stdint.h>

int bw_getc_nonblock(void);
void bw_putc(char c);
void bw_puts(const char *s);
void bw_put_hex(uint32_t v);
void bw_put_dec(uint32_t v);
void bw_printf(const char *fmt, ...);

#endif