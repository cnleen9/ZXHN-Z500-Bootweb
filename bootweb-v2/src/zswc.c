/* SPDX-License-Identifier: GPL-2.0-only */
#include "bw_board.h"
#include "bw_crc32.h"
#include "bw_util.h"
#include "bw_zswc.h"

static void copy_field(char *dst, const uint8_t *src, size_t max)
{
    size_t i = 0;
    while (i < max && src[i]) {
        dst[i] = (char)src[i];
        i++;
    }
    dst[i] = 0;
}

int bw_zswc_validate(const uint8_t hdr[BW_ZSWC_HDR_SIZE],
                     uint32_t max_payload, int require_v2,
                     struct bw_zswc_info *out)
{
    struct bw_zswc_info info;
    uint32_t crc, i;

    if (!hdr)
        return -1;
    bw_memset(&info, 0, sizeof(info));
    if (bw_le32(hdr + 0x00) != BW_ZSWC_MAGIC)
        return -2;
    info.format_ver = bw_le32(hdr + 0x04);
    info.payload_len = bw_le32(hdr + 0x08);
    info.payload_crc32 = bw_le32(hdr + 0x0c);
    info.header_len = bw_le32(hdr + 0x10);
    info.flags = bw_le32(hdr + 0x38);
    copy_field(info.build_id, hdr + 0x18, 16);
    copy_field(info.board_id, hdr + 0x28, 16);

    if (info.format_ver != 1u && info.format_ver != 2u)
        return -3;
    if (require_v2 && info.format_ver != 2u)
        return -4;
    if (!info.payload_len || info.payload_len > max_payload)
        return -6;

    if (info.format_ver == 2u) {
        if (info.header_len != BW_ZSWC_HDR_SIZE)
            return -5;
        /* Header CRC32 covers the whole 2 KiB header with +0x14..+0x17 zeroed. */
        crc = bw_crc32_update(0, hdr, 0x14);
        {
            static const uint8_t zero4[4] = {0, 0, 0, 0};
            crc = bw_crc32_update(crc, zero4, 4);
        }
        crc = bw_crc32_update(crc, hdr + 0x18, BW_ZSWC_HDR_SIZE - 0x18);
        if (crc != bw_le32(hdr + 0x14))
            return -7;
    }

    if (require_v2) {
        if (bw_strcmp(info.board_id, BW_BOARD_ID) != 0)
            return -8;
        for (i = 0; i < 16; i++) {
            if (hdr[0x3c + i] != 0u)
                return -9;
        }
    }
    if (out)
        *out = info;
    return 0;
}

int bw_zswc_check_payload(const uint8_t hdr[BW_ZSWC_HDR_SIZE],
                          const uint8_t *payload, uint32_t payload_cap,
                          struct bw_zswc_info *out)
{
    struct bw_zswc_info info;
    int rc = bw_zswc_validate(hdr, BW_SLOTC_PAYLOAD_MAX, 1, &info);
    if (rc)
        return rc;
    if (!payload || info.payload_len > payload_cap)
        return -10;
    if (bw_crc32(payload, info.payload_len) != info.payload_crc32)
        return -11;
    if (out)
        *out = info;
    return 0;
}