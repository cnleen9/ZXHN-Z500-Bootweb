/* SPDX-License-Identifier: GPL-2.0-only */
#include "bw_board.h"
#include "bw_crc32.h"
#include "bw_sysupgrade.h"
#include "bw_util.h"

enum {
    M_NONE = 0, M_CONTROL, M_KERNEL, M_ROOT, M_VHDR
};

int bw_vhdr_validate(const uint8_t vhdr[512],
                     const uint8_t *kernel, uint32_t kernel_len)
{
    static const uint8_t marker[16] = {
        0x33, 0x33, 0x33, 0x33, 0x66, 0x66, 0x66, 0x66,
        0x99, 0x99, 0x99, 0x99, 0xcc, 0xcc, 0xcc, 0xcc
    };
    uint32_t crc;

    if (!vhdr || !kernel)
        return -1;
    if (bw_le32(vhdr + 0x30) != 0x013e0000u)
        return -2;
    if (bw_le32(vhdr + BW_VHDR_KERNEL_CRC_LEN_OFS) != BW_VHDR_KERNEL_CRC_LEN)
        return -3;
    if (bw_memcmp(vhdr + BW_VHDR_SLOT_MARKER_OFS, marker, sizeof(marker)) != 0)
        return -4;
    if (kernel_len < BW_UIMAGE_OFFSET + BW_VHDR_KERNEL_CRC_LEN)
        return -5;
    crc = bw_crc32(kernel + BW_UIMAGE_OFFSET, BW_VHDR_KERNEL_CRC_LEN);
    if (crc != bw_le32(vhdr + BW_VHDR_KERNEL_CRC_OFS))
        return -6;
    if (bw_crc32(vhdr, BW_VHDR_HDR_CRC1_OFS) !=
        bw_le32(vhdr + BW_VHDR_HDR_CRC1_OFS))
        return -7;
    if (bw_crc32(vhdr, BW_VHDR_HDR_CRC2_OFS) !=
        bw_le32(vhdr + BW_VHDR_HDR_CRC2_OFS))
        return -8;
    return 0;
}

static int tar_checksum_ok(const uint8_t *h)
{
    uint32_t want, sum = 0;
    unsigned i;
    if (bw_parse_octal((const char *)h + 148, 8, &want))
        return 0;
    for (i = 0; i < 512; i++)
        sum += (i >= 148 && i < 156) ? (uint32_t)' ' : (uint32_t)h[i];
    return sum == want;
}

static int tar_path_safe(const uint8_t *name, uint32_t namelen)
{
    uint32_t i;
    if (!namelen || name[0] == '/')
        return 0;
    for (i = 0; i < namelen; i++) {
        if (name[i] == 0)
            return 0;
        if (name[i] == '/' && i >= 2 && name[i - 1] == '.' &&
            name[i - 2] == '.' && (i == 2 || name[i - 3] == '/'))
            return 0;
    }
    if (namelen >= 2 && name[namelen - 1] == '.' && name[namelen - 2] == '.' &&
        (namelen == 2 || name[namelen - 3] == '/'))
        return 0;
    return 1;
}

/* Return basename kind, or negative on unknown/unsupported names. */
static int classify_member(const uint8_t *name, uint32_t namelen)
{
    uint32_t start = 0, i, last_slash = 0xffffffffu;
    char base[16];
    uint32_t blen;

    for (i = 0; i < namelen; i++) {
        if (name[i] == '/')
            last_slash = i;
    }
    if (last_slash != 0xffffffffu)
        start = last_slash + 1;
    blen = namelen - start;
    if (!blen || blen >= sizeof(base))
        return -5;
    for (i = 0; i < blen; i++)
        base[i] = (char)name[start + i];
    base[blen] = 0;

    if (bw_strcmp(base, "CONTROL") == 0)
        return M_CONTROL;
    if (bw_strcmp(base, "kernel") == 0)
        return M_KERNEL;
    if (bw_strcmp(base, "root") == 0)
        return M_ROOT;
    if (bw_strcmp(base, "vendor_header") == 0)
        return M_VHDR;
    return -6;
}

int bw_sysupgrade_parse(const uint8_t *buf, size_t len,
                        struct bw_sysupgrade *out)
{
    struct bw_sysupgrade res;
    uint32_t seen = 0;
    size_t off = 0;
    int members = 0;

    if (!buf || !out || len < 1024 || len > BW_RAM_UPLOAD_SIZE)
        return -1;
    bw_memset(&res, 0, sizeof(res));

    while (off + 512 <= len) {
        const uint8_t *h = buf + off;
        uint32_t size = 0;
        int kind;
        uint8_t type;
        uint32_t namelen = 0;
        size_t data_off, next;
        unsigned i;

        /* End-of-archive: a zero block. */
        for (i = 0; i < 512; i++) {
            if (h[i] != 0)
                break;
        }
        if (i == 512)
            break;

        if (!tar_checksum_ok(h))
            return -2;
        if (bw_memcmp(h + 257, "ustar", 5) != 0)
            return -3;
        if (bw_parse_octal((const char *)h + 124, 12, &size))
            return -4;
        type = h[156];
        if (type != '0' && type != 0 && type != '5')
            return -5;
        while (namelen < 100 && h[namelen])
            namelen++;
        if (!tar_path_safe(h, namelen))
            return -6;

        data_off = off + 512;
        if (size > len - data_off)
            return -7;
        next = data_off + (((size_t)size + 511u) & ~(size_t)511u);
        if (next > len || next <= off)
            return -8;

        if (type == '5') {
            off = next;
            continue;
        }
        kind = classify_member(h, namelen);
        if (kind < 0)
            return -6;
        if (seen & (1u << kind))
            return -9;
        seen |= 1u << kind;
        members++;

        switch (kind) {
        case M_CONTROL:
            res.control = buf + data_off;
            res.control_len = size;
            break;
        case M_KERNEL:
            res.kernel = buf + data_off;
            res.kernel_len = size;
            res.kernel_crc32 = bw_crc32(buf + data_off, size);
            break;
        case M_ROOT:
            res.root = buf + data_off;
            res.root_len = size;
            res.root_crc32 = bw_crc32(buf + data_off, size);
            break;
        case M_VHDR:
            res.vhdr = buf + data_off;
            res.vhdr_len = size;
            break;
        default:
            break;
        }
        off = next;
    }

    if (seen != ((1u << M_CONTROL) | (1u << M_KERNEL) |
                 (1u << M_ROOT) | (1u << M_VHDR)))
        return -10;
    if (members != 4)
        return -11;

    /* CONTROL: exact board line. */
    if (res.control_len < 20 ||
        bw_memcmp(res.control, "BOARD=zte_zxhn-z500\n", 20) != 0)
        return -12;

    /* kernel: ZTE slot marker + uImage at +0x20, exact partition bound. */
    if (res.kernel_len < BW_UIMAGE_OFFSET + 64u ||
        res.kernel_len > BW_KERNEL2_SIZE)
        return -13;
    {
        static const uint8_t slot_marker[16] = {
            0x33, 0x33, 0x33, 0x33, 0xcc, 0xcc, 0xcc, 0xcc,
            0x88, 0x88, 0x88, 0x88, 0xdd, 0xdd, 0xdd, 0xdd
        };
        const uint8_t *u = res.kernel + BW_UIMAGE_OFFSET;
        uint32_t ih_size;
        if (bw_memcmp(res.kernel, slot_marker, 16) != 0)
            return -14;
        if (u[0] != 0x27 || u[1] != 0x05 || u[2] != 0x19 || u[3] != 0x56)
            return -15;
        ih_size = bw_be32(u + 12);
        if (!ih_size || ih_size > BW_VHDR_KERNEL_CRC_LEN ||
            BW_UIMAGE_OFFSET + 64u + ih_size > res.kernel_len)
            return -16;
    }

    /* root: squashfs, declared bytes_used within member and 8 MiB partition. */
    if (res.root_len < 96 || res.root_len > BW_OPENWRT_SIZE)
        return -17;
    if (bw_le32(res.root) != 0x73717368u) /* "hsqs" little-endian */
        return -18;
    res.root_bytes_used = bw_le64(res.root + 0x28);
    if (res.root_bytes_used < 96 || res.root_bytes_used > res.root_len)
        return -19;

    /* vendor_header: 512 bytes, generated rules and kernel CRC match. */
    if (res.vhdr_len != BW_VHDR_SIZE)
        return -20;
    if (bw_vhdr_validate(res.vhdr, res.kernel, res.kernel_len))
        return -21;
    res.vhdr_kernel_crc32 = bw_le32(res.vhdr + BW_VHDR_KERNEL_CRC_OFS);

    *out = res;
    return 0;
}

const char *bw_sysupgrade_strerror(int code)
{
    switch (code) {
    case 0: return "ok";
    case -1: return "invalid buffer or size";
    case -2: return "bad tar header checksum";
    case -3: return "not an uncompressed ustar tar";
    case -4: return "bad tar size field";
    case -5: return "unsupported tar entry type";
    case -6: return "unknown/unsafe tar member";
    case -7: return "truncated tar member";
    case -8: return "tar alignment overflow";
    case -9: return "duplicate tar member";
    case -10: return "missing required tar member";
    case -11: return "unexpected member count";
    case -12: return "CONTROL BOARD mismatch";
    case -13: return "kernel size out of range";
    case -14: return "kernel slot marker mismatch";
    case -15: return "kernel uImage magic mismatch";
    case -16: return "kernel uImage size invalid";
    case -17: return "root size out of range";
    case -18: return "root squashfs magic mismatch";
    case -19: return "root squashfs size invalid";
    case -20: return "vendor_header size != 512";
    case -21: return "vendor_header validation failed";
    default: return "unknown sysupgrade error";
    }
}