#ifndef _SYS_ELF_REACTOS_H_
#define _SYS_ELF_REACTOS_H_ 1

#define TYPE_PEHEADER (SHT_LOOS+1)
#define ADDR24_MASK 0x03fffffc

#define IMAGE_SUBSYSTEM_ELF 0x454C
#define RTL_USER_PROCESS_PARAMETERS_LINUX 0x01000000
/* Initial thread's PT_TLS block for standalone native executables. */
#define AT_REACTOS_TLS 0x454C
#define ELF_ADDRESS_UNMAPPED ((ULONGLONG)-1)

#define ThreadElfDispatcher ((THREADINFOCLASS)0x454C)
#define ThreadElfTls        ((THREADINFOCLASS)0x454D)

#ifdef _M_IX86
#define ELF_TLS_FIRST 12
#define ELF_TLS_COUNT 3

typedef struct _ELF_TLS_DESCRIPTOR
{
    ULONG Index;
    ULONG Base;
    ULONG Limit;
    ULONG Flags;
} ELF_TLS_DESCRIPTOR;
#endif

#define SectionElfImageInformation ((SECTION_INFORMATION_CLASS)0x454C)
#define SectionElfProgramHeaders   ((SECTION_INFORMATION_CLASS)0x454D)
#define SectionElfInterpreter      ((SECTION_INFORMATION_CLASS)0x454E)

#define ProcessElfImageInformation ((PROCESSINFOCLASS)0x454C)
#define ProcessElfProgramHeaders   ((PROCESSINFOCLASS)0x454D)
#define ProcessElfInterpreter      ((PROCESSINFOCLASS)0x454E)

/* Add the mapped base minus ImageBase to ELF virtual addresses.
 * PhAddress and InterpAddress are ELF_ADDRESS_UNMAPPED when not in a PT_LOAD. */
typedef struct _ELF_IMAGE_INFORMATION
{
    UCHAR Class;
    UCHAR Data;
    UCHAR OsAbi;
    UCHAR AbiVersion;
    USHORT Type;
    USHORT Machine;
    ULONG Flags;
    ULONG PhNum;
    ULONG PhEntSize;
    ULONGLONG ImageBase;
    ULONGLONG ImageSize;
    ULONGLONG EntryPoint;
    ULONGLONG PhOffset;
    ULONGLONG PhAddress;
    ULONGLONG InterpOffset;
    ULONGLONG InterpSize;
    ULONGLONG InterpAddress;
    ULONGLONG DynamicAddress;
    ULONGLONG DynamicSize;
    ULONGLONG TlsAddress;
    ULONGLONG TlsFileSize;
    ULONGLONG TlsMemorySize;
    ULONGLONG TlsAlignment;
    ULONGLONG Alignment;
    ULONGLONG StackSize;
    ULONGLONG RelroAddress;
    ULONGLONG RelroSize;
    ULONG StackFlags;
} ELF_IMAGE_INFORMATION, *PELF_IMAGE_INFORMATION;

#endif/*_SYS_ELF_REACTOS_H_*/
