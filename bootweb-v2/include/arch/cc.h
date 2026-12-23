/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_LWIP_ARCH_CC_H
#define BW_LWIP_ARCH_CC_H

#include <stdint.h>
#include <stddef.h>

extern uint32_t bw_rand32(void);

typedef uint8_t  u8_t;
typedef int8_t   s8_t;
typedef uint16_t u16_t;
typedef int16_t  s16_t;
typedef uint32_t u32_t;
typedef int32_t  s32_t;
typedef uintptr_t mem_ptr_t;

#define U16_F "hu"
#define S16_F "hd"
#define X16_F "hx"
#define U32_F "u"
#define S32_F "d"
#define X32_F "x"
#define SZT_F "zu"

#ifndef BYTE_ORDER
#define BYTE_ORDER LITTLE_ENDIAN
#endif
#ifndef LITTLE_ENDIAN
#define LITTLE_ENDIAN 1234
#endif
#ifndef BIG_ENDIAN
#define BIG_ENDIAN 4321
#endif

#define PACK_STRUCT_BEGIN
#define PACK_STRUCT_STRUCT __attribute__((packed))
#define PACK_STRUCT_END
#define PACK_STRUCT_FIELD(x) x

#define LWIP_CHKSUM_ALGORITHM 2
#define LWIP_PLATFORM_CHKSUM_SUM
#define LWIP_PROVIDE_ERRNO 1

#ifndef LWIP_NO_STDDEF_H
#define LWIP_NO_STDDEF_H 0
#endif
#ifndef LWIP_NO_STDINT_H
#define LWIP_NO_STDINT_H 0
#endif

#endif