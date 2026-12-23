/* SPDX-License-Identifier: GPL-2.0-only */
/* ZX279128S bootweb v2 linker script: linked at 0x43000000, hard 1 MiB cap. */
ENTRY(bootweb_standalone)

MEMORY
{
    RAM (rwx) : ORIGIN = 0x43000000, LENGTH = 0x00100000
}

SECTIONS
{
    . = 0x43000000;

    .text : {
        KEEP(*(.text.boot))
        *(.text*)
        *(.rodata*)
    } > RAM

    .data : {
        *(.data*)
    } > RAM

    . = ALIGN(4);
    __bss_start = .;
    .bss : {
        *(.bss*)
        *(COMMON)
    } > RAM
    . = ALIGN(4);
    __bss_end = .;

    __stack_top = 0x43fff000;
    __image_end = .;

    ASSERT(. <= 0x43100000, "bootweb code/data/bss exceeds 1 MiB window")
    ASSERT(__stack_top > . + 0x10000, "stack overlaps image")
}