/* SPDX-License-Identifier: GPL-2.0-or-later */
ENTRY(_start)
PHDRS
{
    text PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
}

SECTIONS
{
    . = 0x10400000;
    .text : { *(.text*) *(.rodata*) } :text
    . = ALIGN(0x1000);
    .data : { *(.data*) *(.got*) BYTE(0) } :data
    /DISCARD/ : { *(.note*) }
}
