/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native ELF image sections
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/iofuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/umfuncs.h>
#include <reactos/elf/common.h>
#include <reactos/elf/elf32.h>
#include <reactos/elf/elf64.h>
#include <reactos/elf/reactos.h>

static HANDLE Child;
static OBJECT_ATTRIBUTES FileAttributes;
static DECLSPEC_ALIGN(8) UCHAR FileData[0x4000];

#define Check(Expression) do { \
    if (!(Expression)) { \
        DbgPrint("ntelf: line %d failed: %s\n", __LINE__, #Expression); \
        if (Child) NtTerminateProcess(Child, STATUS_UNSUCCESSFUL); \
        NtTerminateProcess(NtCurrentProcess(), STATUS_UNSUCCESSFUL); \
    } \
} while (0)

static NTSTATUS
CreateImage(PHANDLE Section)
{
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Start = {{0}};
    HANDLE File;
    NTSTATUS Status;

    Check(NT_SUCCESS(NtCreateFile(
        &File, FILE_GENERIC_WRITE, &FileAttributes, &Io, NULL, FILE_ATTRIBUTE_NORMAL, 0, FILE_OVERWRITE,
        FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0)));
    Check(NT_SUCCESS(NtWriteFile(File, NULL, NULL, NULL, &Io, FileData, sizeof(FileData), &Start, NULL)));
    Check(Io.Information == sizeof(FileData));
    NtClose(File);
    Check(NT_SUCCESS(NtOpenFile(
        &File, FILE_GENERIC_READ | FILE_EXECUTE, &FileAttributes, &Io, FILE_SHARE_READ | FILE_SHARE_DELETE, 0)));
    Status = NtCreateSection(Section, SECTION_ALL_ACCESS, NULL, NULL, PAGE_READONLY, SEC_IMAGE, File);
    NtClose(File);
    return Status;
}

static PUCHAR
Map(HANDLE Section, HANDLE Process, SIZE_T Size)
{
    SIZE_T ViewSize = 0;
    PVOID Address = NULL;

    Check(
        NT_SUCCESS(NtMapViewOfSection(Section, Process, &Address, 0, 0, NULL, &ViewSize, ViewUnmap, 0, PAGE_READONLY)));
    Check(ViewSize == Size);
    return Address;
}

static VOID
CheckProtection(PUCHAR Base, ULONG Offset, ULONG Protection)
{
    MEMORY_BASIC_INFORMATION Info;
    SIZE_T Length;

    Check(NT_SUCCESS(
        NtQueryVirtualMemory(NtCurrentProcess(), Base + Offset, MemoryBasicInformation, &Info, sizeof(Info), &Length)));
    Check(Info.AllocationBase == Base && Info.Type == MEM_IMAGE && Info.Protect == Protection);
}

static VOID
TestImageUpdate(ULONG FileOffset, ULONG ViewOffset, SIZE_T ViewSize)
{
    HANDLE File, Section;
    IO_STATUS_BLOCK Io;
    LARGE_INTEGER Start = {{0}};
    PUCHAR Base;
    ULONG i;

    Check(NT_SUCCESS(NtCreateFile(
        &File, FILE_GENERIC_READ | FILE_GENERIC_WRITE | FILE_EXECUTE, &FileAttributes, &Io, NULL, FILE_ATTRIBUTE_NORMAL,
        0, FILE_OVERWRITE, FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0)));
    for (i = 0; i < 2; i++)
    {
        FileData[FileOffset]++;
        Check(NT_SUCCESS(NtWriteFile(File, NULL, NULL, NULL, &Io, FileData, sizeof(FileData), &Start, NULL)));
        Check(NT_SUCCESS(NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, NULL, PAGE_READONLY, SEC_IMAGE, File)));
        Base = Map(Section, NtCurrentProcess(), ViewSize);
        NtClose(Section);
        Check(Base[ViewOffset] == FileData[FileOffset]);
        Check(NT_SUCCESS(NtUnmapViewOfSection(NtCurrentProcess(), Base)));
    }
    NtClose(File);
}

static VOID
TestPeDefaultBase(VOID)
{
    PIMAGE_DOS_HEADER Dos = (PVOID)FileData;
    PIMAGE_NT_HEADERS Nt = (PVOID)(FileData + 0x80);
    PIMAGE_SECTION_HEADER Text = (PVOID)(Nt + 1);
    SECTION_IMAGE_INFORMATION Image;
    HANDLE Section;

    RtlZeroMemory(FileData, sizeof(FileData));
    Dos->e_magic = IMAGE_DOS_SIGNATURE;
    Dos->e_lfanew = 0x80;
    Nt->Signature = IMAGE_NT_SIGNATURE;
    Nt->FileHeader.Machine = IMAGE_FILE_MACHINE_NATIVE;
    Nt->FileHeader.NumberOfSections = 1;
    Nt->FileHeader.SizeOfOptionalHeader = sizeof(Nt->OptionalHeader);
    Nt->FileHeader.Characteristics = IMAGE_FILE_EXECUTABLE_IMAGE;
    Nt->OptionalHeader.Magic = IMAGE_NT_OPTIONAL_HDR_MAGIC;
    Nt->OptionalHeader.SectionAlignment = 0x1000;
    Nt->OptionalHeader.FileAlignment = 0x200;
    Nt->OptionalHeader.SizeOfHeaders = 0x200;
    Nt->OptionalHeader.SizeOfImage = 0x2000;
    Nt->OptionalHeader.AddressOfEntryPoint = 0x1000;
    Nt->OptionalHeader.SizeOfCode = 0x200;
    Text->VirtualAddress = 0x1000;
    Text->PointerToRawData = Text->SizeOfRawData = Text->Misc.VirtualSize = 0x200;
    Text->Characteristics = IMAGE_SCN_MEM_EXECUTE | IMAGE_SCN_MEM_READ | IMAGE_SCN_CNT_CODE;
    Check(NT_SUCCESS(CreateImage(&Section)));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionImageInformation, &Image, sizeof(Image), NULL)));
    Check(Image.TransferAddress == (PVOID)0x401000);
    NtClose(Section);
    TestImageUpdate(0x200, 0x1000, 0x2000);
    Nt->OptionalHeader.AddressOfEntryPoint = 0;
    Check(NT_SUCCESS(CreateImage(&Section)));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionImageInformation, &Image, sizeof(Image), NULL)));
    Check(!Image.TransferAddress && !Image.ImageContainsCode);
    NtClose(Section);
}

static VOID
TestExecutable(VOID)
{
    Elf32_Ehdr *Header = (PVOID)FileData;
    Elf32_Phdr *Load = (PVOID)(FileData + 0x3000);
    ELF_IMAGE_INFORMATION Elf;
    SECTION_IMAGE_INFORMATION Image;
    HANDLE Section;
    PUCHAR Base;
    PVOID Address = NULL;
    SIZE_T Size = 0;

    RtlZeroMemory(FileData, sizeof(FileData));
    RtlCopyMemory(Header->e_ident, ELFMAG, SELFMAG);
    Header->e_ident[EI_CLASS] = ELFCLASS32;
    Header->e_ident[EI_DATA] = ELFDATA2LSB;
    Header->e_ident[EI_VERSION] = Header->e_version = EV_CURRENT;
    Header->e_type = ET_EXEC;
    Header->e_machine = EM_386;
    Header->e_ehsize = sizeof(*Header);
    Header->e_phoff = 0x3000;
    Header->e_phnum = 1;
    Header->e_phentsize = sizeof(*Load);
    Header->e_entry = 0x8048110;
    Load->p_type = PT_LOAD;
    Load->p_flags = PF_R | PF_X;
    Load->p_vaddr = 0x8048100;
    Load->p_offset = 0x100;
    Load->p_filesz = Load->p_memsz = 0x100;
    Load->p_align = 0x1000;
    FileData[0x110] = 0x5A;
    Check(NT_SUCCESS(CreateImage(&Section)));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionElfImageInformation, &Elf, sizeof(Elf), NULL)));
    Check(Elf.PhAddress == ELF_ADDRESS_UNMAPPED && Elf.ImageBase == 0x8048000);
    Check(NT_SUCCESS(NtQuerySection(Section, SectionElfInterpreter, NULL, 0, &Size)) && !Size);
    Check(NT_SUCCESS(NtQuerySection(Section, SectionImageInformation, &Image, sizeof(Image), NULL)));
    Check(Image.MaximumStackSize >= 0x100000 && !Elf.StackFlags && !Elf.StackSize);
    Check(Image.Machine == IMAGE_FILE_MACHINE_I386 && Image.TransferAddress == (PVOID)0x8048110);
    Base = Map(Section, NtCurrentProcess(), 0x1000);
    Check(Base == (PVOID)0x8048000 && Base[0x110] == 0x5A);
    Check(
        NtMapViewOfSection(Section, NtCurrentProcess(), &Address, 0, 0, NULL, &Size, ViewUnmap, 0, PAGE_READONLY) ==
        STATUS_CONFLICTING_ADDRESSES);
    NtClose(Section);
    Check(NT_SUCCESS(NtUnmapViewOfSection(NtCurrentProcess(), Base)));

    TestImageUpdate(0x110, 0x110, 0x1000);
    Load->p_flags = PF_R;
    Check(CreateImage(&Section) == STATUS_INVALID_IMAGE_FORMAT);
    Header->e_machine = EM_IA_64;
    Check(NT_SUCCESS(CreateImage(&Section)));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionImageInformation, &Image, sizeof(Image), NULL)));
    Check(Image.Machine == IMAGE_FILE_MACHINE_UNKNOWN);
    NtClose(Section);
    Header->e_machine = EM_386;
    Load->p_flags |= PF_X;
    Header->e_entry = 0x8048200;
    Check(CreateImage(&Section) == STATUS_INVALID_IMAGE_FORMAT);
    Header->e_entry = 0x8048110;
    Load->p_filesz++;
    Check(CreateImage(&Section) == STATUS_INVALID_IMAGE_FORMAT);
    Load->p_filesz--;
    Load->p_offset = 0x4100;
    Check(CreateImage(&Section) == STATUS_INVALID_IMAGE_FORMAT);
    Load->p_offset = 0x101;
    Check(CreateImage(&Section) == STATUS_INVALID_IMAGE_FORMAT);
}

static VOID
TestSharedObject(VOID)
{
    static const CHAR Interpreter[] = "/lib64/ld-linux-x86-64.so.2";
    Elf64_Ehdr *Header = (PVOID)FileData;
    Elf64_Phdr *Ph = (PVOID)(Header + 1);
    Elf64_Phdr Headers[7];
    ELF_IMAGE_INFORMATION Elf;
    SECTION_IMAGE_INFORMATION Image;
    SECTION_BASIC_INFORMATION Basic;
    HANDLE Section;
    PUCHAR Base, Other, Remote;
    SIZE_T Size;
    CHAR Name[sizeof(Interpreter)];
    UCHAR Value;

    RtlFillMemory(FileData, sizeof(FileData), 0xA5);
    RtlZeroMemory(FileData, 0x1000);
    RtlCopyMemory(Header->e_ident, ELFMAG, SELFMAG);
    Header->e_ident[EI_CLASS] = ELFCLASS64;
    Header->e_ident[EI_DATA] = ELFDATA2LSB;
    Header->e_ident[EI_VERSION] = Header->e_version = EV_CURRENT;
    Header->e_type = ET_DYN;
    Header->e_machine = EM_X86_64;
    Header->e_ehsize = sizeof(*Header);
    Header->e_phoff = sizeof(*Header);
    Header->e_phnum = RTL_NUMBER_OF(Headers);
    Header->e_phentsize = sizeof(*Ph);
    Header->e_entry = 0x200;
    Ph[0].p_type = PT_INTERP;
    Ph[0].p_offset = 0x2700;
    Ph[0].p_filesz = sizeof(Interpreter);
    RtlCopyMemory(FileData + 0x2700, Interpreter, sizeof(Interpreter));
    Ph[1].p_type = PT_LOAD;
    Ph[1].p_flags = PF_R | PF_X;
    Ph[1].p_filesz = Ph[1].p_memsz = 0x300;
    Ph[1].p_align = 0x200000;
    Ph[2].p_type = PT_LOAD;
    Ph[2].p_flags = PF_R;
    Ph[2].p_vaddr = 0x3100;
    Ph[2].p_offset = 0x1100;
    Ph[2].p_filesz = 0x23;
    Ph[2].p_memsz = 0x100;
    Ph[3].p_type = PT_LOAD;
    Ph[3].p_flags = PF_R | PF_W;
    Ph[3].p_vaddr = 0x3200;
    Ph[3].p_offset = 0x2200;
    Ph[3].p_filesz = 0x41;
    Ph[3].p_memsz = 0x1800;
    FileData[0x2200] = 0x5A;
    Ph[4].p_type = PT_TLS;
    Ph[4].p_vaddr = 0x3210;
    Ph[4].p_offset = 0x2210;
    Ph[4].p_filesz = 8;
    Ph[4].p_memsz = 16;
    Ph[4].p_align = 16;
    Ph[5].p_type = PT_GNU_STACK;
    Ph[5].p_flags = PF_R | PF_W | PF_X;
    Ph[5].p_memsz = 0x200000;
    Ph[6].p_type = PT_GNU_RELRO;
    Ph[6].p_vaddr = 0x3200;
    Ph[6].p_memsz = 0xE00;

    /* The first two loads share a page, in reverse address order. */
    Headers[0] = Ph[1];
    Ph[1] = Ph[3];
    Ph[3] = Headers[0];
    Check(NT_SUCCESS(CreateImage(&Section)));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionBasicInformation, &Basic, sizeof(Basic), NULL)));
    Check((Basic.Attributes & SEC_IMAGE) && Basic.Size.QuadPart == 0x5000);
    Check(NT_SUCCESS(NtQuerySection(Section, SectionImageInformation, &Image, sizeof(Image), NULL)));
    Check(Image.SubSystemType == IMAGE_SUBSYSTEM_ELF && Image.Machine == IMAGE_FILE_MACHINE_AMD64);
    Check(NT_SUCCESS(NtQuerySection(Section, SectionElfImageInformation, &Elf, sizeof(Elf), &Size)));
    Check(Size == sizeof(Elf) && Elf.Class == ELFCLASS64 && Elf.Type == ET_DYN);
    Check(Image.MaximumStackSize == 0x200000 && Elf.StackSize == 0x200000);
    Check(Elf.StackFlags == (PF_R | PF_W | PF_X));
    Check(Elf.RelroAddress == 0x3200 && Elf.RelroSize == 0xE00);
    Check(Elf.PhAddress == sizeof(*Header) && Elf.PhNum == Header->e_phnum);
    Check(Elf.InterpAddress == ELF_ADDRESS_UNMAPPED && Elf.InterpSize == sizeof(Name));
    Check(Elf.TlsAddress == 0x3210 && Elf.TlsFileSize == 8 && Elf.TlsMemorySize == 16);
    Check(NtQuerySection(Section, SectionElfInterpreter, NULL, 0, &Size) == STATUS_BUFFER_TOO_SMALL);
    Check(Size == sizeof(Name));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionElfInterpreter, Name, sizeof(Name), NULL)));
    Check(RtlCompareMemory(Name, Interpreter, sizeof(Name)) == sizeof(Name));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionElfProgramHeaders, Headers, sizeof(Headers), NULL)));
    Check(RtlCompareMemory(Ph, Headers, sizeof(Headers)) == sizeof(Headers));
    Base = Map(Section, NtCurrentProcess(), 0x5000);
    Other = Map(Section, NtCurrentProcess(), 0x5000);
    Check(Base != Other && !(((ULONG_PTR)Base | (ULONG_PTR)Other) & 0x1FFFFF));
    Check(Base + 0x200 == Image.TransferAddress);
    CheckProtection(Base, 0, PAGE_EXECUTE_READ);
    CheckProtection(Base, 0x1000, PAGE_NOACCESS);
    CheckProtection(Base, 0x3000, PAGE_READWRITE);
    Check(Base[0x3100] == 0xA5 && Base[0x3122] == 0xA5 && !Base[0x3123] && !Base[0x31FF]);
    Check(Base[0x3200] == 0x5A && Base[0x3240] == 0xA5 && !Base[0x3241] && !Base[0x49FF]);
    Base[0x3200] = Base[0x4100] = 0xFF;
    Check(Other[0x3200] == 0x5A && !Other[0x4100]);
    Remote = Map(Section, Child, 0x5000);
    Check(NT_SUCCESS(NtReadVirtualMemory(Child, Remote + 0x3200, &Value, 1, NULL)) && Value == 0x5A);
    Value = 0x17;
    Check(NT_SUCCESS(NtWriteVirtualMemory(Child, Remote + 0x3200, &Value, 1, NULL)));
    Check(Other[0x3200] == 0x5A && Base[0x3200] == 0xFF);
    NtClose(Section);
    Check(NT_SUCCESS(NtUnmapViewOfSection(Child, Remote)));
    Check(NT_SUCCESS(NtUnmapViewOfSection(NtCurrentProcess(), Base + 0x4100)));
    Check(NT_SUCCESS(NtUnmapViewOfSection(NtCurrentProcess(), Other)));
    Ph[2].p_memsz++;
    Check(CreateImage(&Section) == STATUS_INVALID_IMAGE_FORMAT);
    Ph[2].p_memsz--;
    Ph[5].p_flags &= ~PF_X;
    Header->e_entry = 0;
    Ph[0].p_type = PT_NULL;
    Check(NT_SUCCESS(CreateImage(&Section)));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionImageInformation, &Image, sizeof(Image), NULL)));
    Check(!Image.TransferAddress && (Image.ImageCharacteristics & IMAGE_FILE_DLL));
    Check(NT_SUCCESS(NtQuerySection(Section, SectionElfImageInformation, &Elf, sizeof(Elf), NULL)));
    Check(Elf.StackFlags == (PF_R | PF_W));
    NtClose(Section);
    Ph[1].p_vaddr = ELF_ADDRESS_UNMAPPED - 0xDFF;
    Check(CreateImage(&Section) == STATUS_INVALID_IMAGE_FORMAT);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PUNICODE_STRING Image = &RtlNormalizeProcessParams(Peb->ProcessParameters)->ImagePathName;
    UNICODE_STRING Path;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK Io;
    HANDLE File, Section;
    ELF_IMAGE_INFORMATION Elf;

    InitializeObjectAttributes(&Attributes, Image, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Check(NT_SUCCESS(
        NtOpenFile(&File, FILE_GENERIC_READ | FILE_EXECUTE, &Attributes, &Io, FILE_SHARE_READ | FILE_SHARE_DELETE, 0)));
    Check(NT_SUCCESS(NtCreateSection(&Section, SECTION_ALL_ACCESS, NULL, NULL, PAGE_READONLY, SEC_IMAGE, File)));
    NtClose(File);
    Check(NtQuerySection(Section, SectionElfImageInformation, &Elf, sizeof(Elf), NULL) == STATUS_INVALID_IMAGE_FORMAT);
    Check(
        NT_SUCCESS(NtCreateProcess(&Child, PROCESS_ALL_ACCESS, NULL, NtCurrentProcess(), FALSE, Section, NULL, NULL)));
    NtClose(Section);
    Check(NT_SUCCESS(RtlDuplicateUnicodeString(RTL_DUPLICATE_UNICODE_STRING_NULL_TERMINATE, Image, &Path)));
    Path.Buffer[Path.Length / sizeof(WCHAR) - 1] = L'~';
    InitializeObjectAttributes(&FileAttributes, &Path, OBJ_CASE_INSENSITIVE, NULL, NULL);
    Check(NT_SUCCESS(NtCreateFile(
        &File, FILE_GENERIC_WRITE, &FileAttributes, &Io, NULL, FILE_ATTRIBUTE_NORMAL, 0, FILE_CREATE,
        FILE_SYNCHRONOUS_IO_NONALERT, NULL, 0)));
    NtClose(File);
    TestPeDefaultBase();
    TestExecutable();
    TestSharedObject();
    Check(NT_SUCCESS(NtDeleteFile(&FileAttributes)));
    RtlFreeUnicodeString(&Path);
    NtTerminateProcess(Child, STATUS_SUCCESS);
    NtClose(Child);
    DbgPrint("ntelf: passed\n");
    NtTerminateProcess(NtCurrentProcess(), STATUS_SUCCESS);
}
