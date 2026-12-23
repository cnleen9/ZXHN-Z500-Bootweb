/* SPDX-License-Identifier: GPL-2.0-only */
#include <stddef.h>
#include <stdint.h>

extern void bws_start(void);
extern uint32_t __bss_start;
extern uint32_t __bss_end;

/* Identity-mapped 1 MiB sections:
 *   0x43000000..0x43ffffff (bootweb image + bss + stack)  Normal WBWA cached
 *   0x90000000..0x9fffffff (GMAC / CRMs / SPIFC / UART)   Shared Device
 *   everything else (incl. 0x41000000 GMAC DMA arena)     Normal non-cacheable
 * The DMA arena stays non-cacheable so the existing polling GMAC driver keeps
 * working without per-packet cache maintenance. */
#define L1_ENTRIES      4096u
#define L1_INDEX(addr)  ((addr) >> 20)

#define SEC_NORMAL      0x00000002u
#define SEC_BIT_B       0x00000004u
#define SEC_BIT_C       0x00000008u
#define SEC_XN          0x00000010u
#define SEC_AP_FULL     0x00000c00u
#define SEC_TEX1        0x00001000u
#define SEC_SHAREABLE   0x00010000u

#define ATTR_NORMAL_NC  (SEC_NORMAL | SEC_AP_FULL | SEC_TEX1 | SEC_XN)
#define ATTR_DEVICE     (SEC_NORMAL | SEC_AP_FULL | SEC_BIT_B | SEC_XN)
/* TEX=000, C=1, B=1: Normal memory, write-back cacheable.
 * TEX=001 with TRE disabled is not the same encoding Linux uses (Linux runs
 * with SCTLR.TRE=1 and PRRR/NMRR remapping), so stick to the classic
 * TEX=0 / C / B encoding here. */
#define ATTR_NORMAL_WB  (SEC_NORMAL | SEC_AP_FULL | SEC_BIT_C | SEC_BIT_B)

static uint32_t l1_table[L1_ENTRIES] __attribute__((aligned(16384)));

static void mmu_build_table(void)
{
    uint32_t i;

    for (i = 0; i < L1_ENTRIES; i++)
        l1_table[i] = (i << 20) | ATTR_NORMAL_NC;
    /* Packet-processor / bridge registers (0x380000..) and Cortex-A9
     * global timer (0x800200) are MMIO and must be Device memory: as Normal
     * non-cacheable, writes can sit in the write buffer and reorder. */
    for (i = L1_INDEX(0x00300000u); i < L1_INDEX(0x00400000u); i++)
        l1_table[i] = (i << 20) | ATTR_DEVICE;
    for (i = L1_INDEX(0x00800000u); i < L1_INDEX(0x01000000u); i++)
        l1_table[i] = (i << 20) | ATTR_DEVICE;
    for (i = L1_INDEX(0x90000000u); i < L1_INDEX(0xa0000000u); i++)
        l1_table[i] = (i << 20) | ATTR_DEVICE;
    for (i = L1_INDEX(0x43000000u); i < L1_INDEX(0x44000000u); i++)
        l1_table[i] = (i << 20) | ATTR_NORMAL_WB;
}

/* Invalidate the whole D-cache by set/way.  On a warm reboot (e.g. the
 * bootweb self-upgrade path) dirty lines from the previous boot can still
 * sit in cache; a clean would write that stale data back over freshly
 * zeroed BSS, while an invalidate simply drops them. */
static void dcache_invalidate_all(void)
{
    uint32_t ccsidr, line, sets, ways, way, set, op;

    __asm__ volatile("mrc p15, 1, %0, c0, c0, 0" : "=r"(ccsidr));
    line = (ccsidr & 0x7u) + 4u;
    sets = ((ccsidr >> 13) & 0x7fffu) + 1u;
    ways = ((ccsidr >> 3) & 0x3ffu) + 1u;
    for (way = 0; way < ways; way++) {
        for (set = 0; set < sets; set++) {
            op = (way << 30) | (set << line);
            __asm__ volatile("mcr p15, 0, %0, c7, c6, 2" : : "r"(op));
        }
    }
    __asm__ volatile("dsb\n\tisb" ::: "memory");
}

__attribute__((section(".text.boot"), noreturn))
void bootweb_standalone(void)
{
    uint32_t *p;
    uint32_t sp = 0x43fff000u;
    uint32_t r0;

    __asm__ volatile("cpsid if\n\t"
                     "mov sp, %0\n\t"
                     : : "r"(sp) : "memory");

    /* Make sure MMU and caches are off before touching BSS/stack. */
    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0\n\t"
                     "bic %0, %0, #(1 << 0)\n\t"
                     "bic %0, %0, #(1 << 2)\n\t"
                     "bic %0, %0, #(1 << 12)\n\t"
                     "mcr p15, 0, %0, c1, c0, 0\n\t"
                     "isb" : "=&r"(r0) : : "memory");

    dcache_invalidate_all();

    for (p = &__bss_start; p < &__bss_end; p++)
        *p = 0;

    mmu_build_table();
    __asm__ volatile("dsb" ::: "memory");

    /* Invalidate I-cache and TLB, install identity L1 table, all domains
     * client, then enable MMU + D-cache + I-cache. */
    r0 = 0;
    __asm__ volatile("mcr p15, 0, %0, c7, c5, 0\n\t"   /* ICIALLU */
                     "mcr p15, 0, %0, c8, c7, 0\n\t"   /* TLBIALL */
                     "mcr p15, 0, %0, c2, c0, 2\n\t"   /* TTBCR = 0 */
                     : : "r"(r0) : "memory");
    r0 = (uint32_t)(uintptr_t)l1_table;
    __asm__ volatile("mcr p15, 0, %0, c2, c0, 0" : : "r"(r0) : "memory");
    r0 = 0x55555555u;
    __asm__ volatile("mcr p15, 0, %0, c3, c0, 0" : : "r"(r0) : "memory");
    __asm__ volatile("dsb\n\tisb" ::: "memory");

    __asm__ volatile("mrc p15, 0, %0, c1, c0, 0" : "=r"(r0));
    r0 |= (1u << 0) | (1u << 2) | (1u << 12); /* M, C, I */
    __asm__ volatile("mcr p15, 0, %0, c1, c0, 0" : : "r"(r0) : "memory");
    __asm__ volatile("isb" ::: "memory");

    bws_start();
    for (;;)
        __asm__ volatile("wfi" ::: "memory");
}