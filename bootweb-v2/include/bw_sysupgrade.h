/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_SYSUPGRADE_H
#define BW_SYSUPGRADE_H

#include <stddef.h>
#include <stdint.h>

struct bw_sysupgrade {
    const uint8_t *control;
    uint32_t control_len;
    const uint8_t *kernel;
    uint32_t kernel_len;
    uint32_t kernel_crc32;
    const uint8_t *root;
    uint32_t root_len;
    uint32_t root_crc32;
    const uint8_t *vhdr;
    uint32_t vhdr_len;
    uint32_t vhdr_kernel_crc32;
    uint64_t root_bytes_used;
};

/* Parse and fully validate a standard uncompressed OpenWrt sysupgrade tar
 * for zte_zxhn-z500. Does not modify the buffer. Returns 0 on success or a
 * negative error code; bw_sysupgrade_strerror() gives a short message. */
int bw_sysupgrade_parse(const uint8_t *buf, size_t len,
                        struct bw_sysupgrade *out);
const char *bw_sysupgrade_strerror(int code);

/* Exposed for reuse/tests: validate one 512-byte vendor header against the
 * kernel member (which includes the 0x20-byte ZTE slot marker). */
int bw_vhdr_validate(const uint8_t vhdr[512],
                     const uint8_t *kernel, uint32_t kernel_len);

#endif