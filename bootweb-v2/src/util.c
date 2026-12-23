/* SPDX-License-Identifier: GPL-2.0-only */
#include "bw_util.h"

typedef uint32_t __attribute__((may_alias)) bw_alias_u32;

void *bw_memcpy(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;

    if ((((uintptr_t)d ^ (uintptr_t)s) & 3u) == 0u) {
        while (n && ((uintptr_t)d & 3u)) {
            *d++ = *s++;
            n--;
        }
        while (n >= 4u) {
            *(bw_alias_u32 *)d = *(const bw_alias_u32 *)s;
            d += 4;
            s += 4;
            n -= 4u;
        }
    }
    while (n--)
        *d++ = *s++;
    return dst;
}

void *bw_memset(void *dst, int c, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    uint8_t b = (uint8_t)c;

    while (n && ((uintptr_t)d & 3u)) {
        *d++ = b;
        n--;
    }
    if (n >= 4u) {
        uint32_t w = (uint32_t)b * 0x01010101u;
        while (n >= 4u) {
            *(bw_alias_u32 *)d = w;
            d += 4;
            n -= 4u;
        }
    }
    while (n--)
        *d++ = b;
    return dst;
}

int bw_memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *x = (const uint8_t *)a;
    const uint8_t *y = (const uint8_t *)b;
    while (n--) {
        if (*x != *y)
            return (int)*x - (int)*y;
        x++;
        y++;
    }
    return 0;
}

size_t bw_strlen(const char *s)
{
    size_t n = 0;
    while (s && s[n])
        n++;
    return n;
}

int bw_strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

int bw_strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (!n)
        return 0;
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}

void bw_strlcpy(char *dst, const char *src, size_t cap)
{
    size_t i = 0;
    if (!cap)
        return;
    while (src && src[i] && i + 1 < cap) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = 0;
}

int bw_parse_octal(const char *p, size_t n, uint32_t *out)
{
    uint32_t v = 0;
    size_t i = 0;
    int seen = 0;

    while (i < n && (p[i] == ' ' || p[i] == 0))
        i++;
    for (; i < n && p[i] >= '0' && p[i] <= '7'; i++) {
        if (v > 0x1fffffffu)
            return -1;
        v = (v << 3) | (uint32_t)(p[i] - '0');
        seen = 1;
    }
    while (i < n && (p[i] == ' ' || p[i] == 0))
        i++;
    if (!seen || i != n)
        return -1;
    *out = v;
    return 0;
}

uint32_t bw_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

uint64_t bw_le64(const uint8_t *p)
{
    return (uint64_t)bw_le32(p) | ((uint64_t)bw_le32(p + 4) << 32);
}

uint32_t bw_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

#ifndef BW_HOST_TEST
/* GCC may emit calls to these even with -ffreestanding. */
void *memcpy(void *dst, const void *src, size_t n) { return bw_memcpy(dst, src, n); }
void *memset(void *dst, int c, size_t n) { return bw_memset(dst, c, n); }

size_t strlen(const char *s)
{
    return bw_strlen(s);
}

int strncmp(const char *a, const char *b, size_t n)
{
    while (n && *a && *a == *b) {
        a++;
        b++;
        n--;
    }
    if (!n)
        return 0;
    return (unsigned char)*a - (unsigned char)*b;
}

int isxdigit(int c)
{
    return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') ||
           (c >= 'A' && c <= 'F');
}

int atoi(const char *s)
{
    int neg = 0, v = 0;
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    while (*s >= '0' && *s <= '9') {
        v = v * 10 + (*s - '0');
        s++;
    }
    return neg ? -v : v;
}

int raise(int sig)
{
    (void)sig;
    for (;;)
        __asm__ volatile("wfi" ::: "memory");
}
void *memmove(void *dst, const void *src, size_t n)
{
    uint8_t *d = (uint8_t *)dst;
    const uint8_t *s = (const uint8_t *)src;
    if (d < s) {
        while (n--)
            *d++ = *s++;
    } else {
        d += n;
        s += n;
        while (n--)
            *--d = *--s;
    }
    return dst;
}
int memcmp(const void *a, const void *b, size_t n) { return bw_memcmp(a, b, n); }
#endif