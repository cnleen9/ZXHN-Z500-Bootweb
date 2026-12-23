/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_BOARD_H
#define BW_BOARD_H

#include <stdint.h>

#define BW_BOARD_ID          "zx279128s-z500"
#define BW_BUILD_ID          "bootweb-v2-dev"

/* RAM map (see docs/12 §2.2). */
#define BW_RAM_CODE_BASE     0x43000000u
#define BW_RAM_CODE_LIMIT    0x43100000u /* code+data+bss+stack <= 1 MiB */
#define BW_RAM_STACK_TOP     0x43fff000u
#define BW_RAM_UPLOAD_BASE   0x44000000u
#define BW_RAM_UPLOAD_SIZE   0x01000000u /* 16 MiB temporary upload area */
#define BW_RAM_STREAM_BASE   0x45000000u
#define BW_RAM_STREAM_SIZE   0x00040000u /* 256 KiB streaming buffer */

/* SPI-NAND geometry: Winbond W25N01GVZEIR, 128 MiB, 2048+64, 128 KiB block. */
#define BW_FLASH_SIZE        0x08000000u
#define BW_FLASH_BLOCK_SIZE  0x00020000u
#define BW_FLASH_BLOCK_COUNT (BW_FLASH_SIZE / BW_FLASH_BLOCK_SIZE)
#define BW_NAND_PAGE_SIZE    2048u
#define BW_NAND_OOB_SIZE     64u
#define BW_NAND_PAGES_PER_BLOCK (BW_FLASH_BLOCK_SIZE / BW_NAND_PAGE_SIZE)

/* Slot C layout (docs/12 §2.1, corrected 2026-12-22):
 * BWMETA needs one full 128 KiB erase block, so it sits at the last aligned
 * block 0x7ee0000-0x7f00000. Payload capacity is therefore 0xdf800
 * (0x7e00000 + 0xe0000 - 0x800 = 0x7edf800, image ends before BWMETA). */
#define BW_SLOTC_OFFSET      0x07e00000u
#define BW_SLOTC_SIZE        0x00100000u
#define BW_SLOTC_HDR_OFFSET  0x07e00000u
#define BW_SLOTC_HDR_SIZE    0x00000800u
#define BW_SLOTC_PAYLOAD_OFFSET 0x07e00800u
#define BW_SLOTC_PAYLOAD_MAX 0x000df800u
#define BW_SLOTC_IMAGE_SIZE  0x000e0000u /* header + payload, excludes metadata */
#define BW_BWMETA_OFFSET     0x07ee0000u
#define BW_BWMETA_SIZE       0x00020000u

/* Other fixed flash offsets. */
#define BW_SLOT1_VHDR_OFFSET 0x01ae0000u
#define BW_SLOT2_VHDR_OFFSET 0x033e0000u
#define BW_KERNEL2_OFFSET    0x02000000u
#define BW_KERNEL2_SIZE      0x00380000u
#define BW_OPENWRT_OFFSET    0x03400000u
#define BW_OPENWRT_SIZE      0x00800000u
#define BW_SLOT2_FS_OFFSET   0x02380000u
#define BW_SLOT2_FS_SIZE     0x01060000u

/* cspboot expects this CRC for the hidden Slot 2 fs copy. */
#define BW_SLOT2_FS_CRC      0xe1ba9911u

/* Vendor header field rules (zx279128s-mkfw.py). */
#define BW_VHDR_SIZE         0x200u
#define BW_VHDR_SLOT1_OFS    0x01ae0000u
#define BW_VHDR_KERNEL_CRC_OFS 0x3cu
#define BW_VHDR_KERNEL_CRC_LEN_OFS 0x34u
#define BW_VHDR_KERNEL_CRC_LEN 0x37fdccu
#define BW_VHDR_HDR_CRC1_OFS 0xa4u
#define BW_VHDR_HDR_CRC2_OFS 0x1fcu
#define BW_VHDR_SLOT_MARKER_OFS 0xf4u
#define BW_UIMAGE_OFFSET     0x20u

void bw_board_reboot(void);

#endif