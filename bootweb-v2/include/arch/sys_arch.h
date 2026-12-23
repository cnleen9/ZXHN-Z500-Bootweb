/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef BW_LWIP_ARCH_SYS_ARCH_H
#define BW_LWIP_ARCH_SYS_ARCH_H

/* NO_SYS=1: no threading primitives are used. */
#define SYS_ARCH_DECL_PROTECT(lev)
#define SYS_ARCH_PROTECT(lev)
#define SYS_ARCH_UNPROTECT(lev)

#endif