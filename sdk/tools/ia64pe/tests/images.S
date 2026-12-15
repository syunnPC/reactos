/* SPDX-License-Identifier: GPL-2.0-or-later */

.section .rodata,"a","progbits"
.align 8
.global Library
Library:
.incbin "sample.dll"
.global Program
Program:
.incbin "native.exe"
