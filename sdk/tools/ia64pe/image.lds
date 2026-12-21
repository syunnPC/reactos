/* SPDX-License-Identifier: GPL-2.0-or-later */

OUTPUT_FORMAT("elf64-ia64-little")
PHDRS
{
    code PT_LOAD FILEHDR PHDRS FLAGS(5);
    data PT_LOAD FLAGS(6);
    tables PT_LOAD FLAGS(4);
}

SECTIONS
{
    /* Keep SEGREL references to code and unwind info relative to RVA zero. */
    . = 0x2000;
    .text :
    {
        __ImageBase = . - 0x2000;
        __image_base__ = __ImageBase;
        *(.text .text.* .gnu.linkonce.t.*)
    } :code
    PAGE ALIGN(0x2000) : { *(PAGE) } :code
    .rdata ALIGN(0x2000) :
    {
        *(.rodata .rodata.* .gnu.linkonce.r.*)
        KEEP(*(.rdata$T))
        *(.data.rel.ro .data.rel.ro.*)
        *(.opd)
        . = ALIGN(8);
        __CTOR_LIST__ = .;
        QUAD(-1)
        KEEP(*(.ctors))
        KEEP(*(SORT(.ctors.*)))
        QUAD(0)
        __DTOR_LIST__ = .;
        QUAD(-1)
        KEEP(*(.dtors))
        KEEP(*(SORT(.dtors.*)))
        QUAD(0)
        KEEP(*(SORT(.CRT$*)))
    }
    PAGECONS ALIGN(0x2000) : { *(PAGECONS) } :code
    .IA_64.unwind_info ALIGN(0x2000) :
    {
        *(.IA_64.unwind_info* .gnu.linkonce.ia64unwi.*)
    }

    .IA_64.unwind ALIGN(0x2000) :
    {
        *(.IA_64.unwind* .gnu.linkonce.ia64unw.*)
    }

    INIT ALIGN(0x2000) : { *(INIT) } :code
    INITDATA ALIGN(0x2000) : { *(INITDATA) } :data
    PAGEDATA ALIGN(0x2000) : { *(PAGEDATA) } :data
    .sdata ALIGN(0x2000) :
    {
        __gp = ADDR(.sdata) + ((SIZEOF(.sdata) / 2) & ~15);
        KEEP(*(.peptr))
        KEEP(*(.iat))
        . = ALIGN(16);
        *(.got.plt .got .igot.plt .igot)
        *(.sdata .sdata.* .gnu.linkonce.s.*)
        *(.sbss .sbss.* .gnu.linkonce.sb.*)
    } :data
    .data ALIGN(0x2000) :
    {
        *(.data .data.* .gnu.linkonce.d.*)
        KEEP(*(SORT(ATL$*)))
        *(.tls)
        *(SORT(.tls$*))
    } :data
    .bss ALIGN(0x2000) (NOLOAD) :
    {
        *(.bss .bss.* .gnu.linkonce.b.* COMMON)
    }

    .rela.dyn : { *(.rela.*) } :tables
    .dynamic : { *(.dynamic) }
    .dynsym : { *(.dynsym) }
    .dynstr : { *(.dynstr) }
    .hash : { *(.hash) }
    .gnu.hash : { *(.gnu.hash) }
}
