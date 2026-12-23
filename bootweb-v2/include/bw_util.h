/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_UTIL_H
#define BW_UTIL_H

#include <stddef.h>
#include <stdint.h>

void *bw_memcpy(void *dst, const void *src, size_t n);
void *bw_memset(void *dst, int c, size_t n);
int bw_memcmp(const void *a, const void *b, size_t n);
size_t bw_strlen(const char *s);
int bw_strcmp(const char *a, const char *b);
int bw_strncmp(const char *a, const char *b, size_t n);
void bw_strlcpy(char *dst, const char *src, size_t cap);

int bw_parse_octal(const char *p, size_t n, uint32_t *out);
uint32_t bw_le32(const uint8_t *p);
uint64_t bw_le64(const uint8_t *p);
uint32_t bw_be32(const uint8_t *p);

#endif