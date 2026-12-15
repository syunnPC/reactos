/*
 * PROJECT:     ReactOS kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     ELF image sections
 */

#pragma once

typedef struct _MM_ELF_IMAGE
{
    ELF_IMAGE_INFORMATION Info;
    PUCHAR Headers;
    PVOID HeaderBuffer;
    PUCHAR Interpreter;
    PVOID InterpreterBuffer;
} MM_ELF_IMAGE, *PMM_ELF_IMAGE;

VOID
MiFreeElfImage(
    PMM_ELF_IMAGE Elf);

NTSTATUS
MiReadElfPage(
    PMM_SECTION_SEGMENT Segment,
    PMM_ELF_IMAGE Elf,
    PMDL Mdl,
    PEXEFMT_CB_READ_FILE ReadFile);

NTSTATUS
MiChooseElfImageBase(
    PMMSUPPORT AddressSpace,
    PMM_IMAGE_SECTION_OBJECT Image,
    PULONG_PTR BaseAddress);
