/*
 * PROJECT:     ReactOS regression tests
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Verify the ELF entry contract without a C runtime
 */

typedef __UINTPTR_TYPE__ ULONG_PTR;
typedef unsigned int ULONG;
typedef unsigned short USHORT;
typedef unsigned char UCHAR;

#ifdef __x86_64__
#define NTAPI __attribute__((ms_abi))
#elif defined(__i386__)
#define NTAPI __attribute__((stdcall))
#else
#define NTAPI
#endif

#if __SIZEOF_POINTER__ == 8
#define EXPORT_RVA 112
#define PHENT 56
#else
#define EXPORT_RVA 96
#define PHENT 32
#endif

typedef ULONG(NTAPI *FIND_ENTRY)(void *, void ***);
typedef void(NTAPI *TERMINATE)(void *, ULONG);
typedef ULONG(NTAPI *WRITE_FILE)(void *, void *, void *, void *, ULONG_PTR *, const char *, ULONG, void *, void *);
typedef ULONG(NTAPI *GET_DIRECTORY)(ULONG, USHORT *);
typedef void *(NTAPI *ALLOCATE)(void *, ULONG, ULONG_PTR);
typedef UCHAR(NTAPI *FREE)(void *, ULONG, void *);

#if defined(__ia64__) || defined(__aarch64__)
extern const UCHAR _start[] __attribute__((visibility("hidden")));
#else
extern void
_start(void);
#endif

typedef ULONG(NTAPI *QUERY)(void *, void *, ULONG, void *, ULONG_PTR, ULONG_PTR *);
typedef struct
{
    void *Base, *Allocation;
    ULONG AllocationProtect;
    ULONG_PTR Size;
    ULONG State, Protect, Type;
} MEMORY_INFO;

#ifdef TEST_RELOC
static const char Marker[] = "relocated";
static const char *const Pointers[] __attribute__((section(".data.rel.ro"))) = {Marker, Marker + 1, Marker + 2};
static __thread ULONG Initialized __attribute__((used, aligned(64))) = 0x12345678;
static __thread ULONG Zero __attribute__((used));
#endif

static int
Equal(const char *Left, const char *Right)
{
    while (*Left && *Left == *Right)
    {
        Left++;
        Right++;
    }
    return *Left == *Right;
}

static void *
FindExport(UCHAR *Base, const char *Name)
{
    UCHAR *Optional = Base + *(ULONG *)(Base + 0x3c) + 24;
    ULONG *Exports = (ULONG *)(Base + *(ULONG *)(Optional + EXPORT_RVA));
    ULONG *Functions = (ULONG *)(Base + Exports[7]);
    ULONG *Names = (ULONG *)(Base + Exports[8]);
    USHORT *Ordinals = (USHORT *)(Base + Exports[9]);
    ULONG i;

    for (i = 0; i < Exports[6]; i++)
    {
        if (Equal((char *)Base + Names[i], Name))
            return Base + Functions[Ordinals[i]];
    }
    return 0;
}

#define Check(Condition) do { if (!(Condition)) Terminate((void *)-1, 1000 + __LINE__); } while (0)

ULONG_PTR
CheckStack(ULONG_PTR *Stack, ULONG_PTR Finalizer)
{
    void **Peb, **Ldr, **Image, **NtDll;
    UCHAR *Base, *Headers;
    FIND_ENTRY FindEntry;
    void **Module;
    ALLOCATE Allocate;
    FREE Free;
    TERMINATE Terminate;
    void *Block;
    ULONG_PTR Argc = Stack[0], *Aux, Value[32];
    char **Argv = (char **)(Stack + 1), **Env;
    int Found = 0, Interpreted = 0, Pipe = 0;
    ULONG_PTR i, FirstLoad = 0;
    MEMORY_INFO Info;
    QUERY Query;
#ifdef TEST_RELOC
    ULONG *Tls = 0;
#endif

#ifdef __x86_64__
    __asm__("mov %%gs:0x60,%0" : "=r"(Peb));
#elif defined(__i386__)
    __asm__("mov %%fs:0x30,%0" : "=r"(Peb));
#elif defined(__aarch64__)
    __asm__("ldr %0, [x18, #0x60]" : "=r"(Peb));
#elif defined(__ia64__)
    __asm__("mov %0 = r13" : "=r"(Peb));
    Peb = Peb[12];
#endif
    for (i = 0; i < 32; ++i)
        ((volatile ULONG_PTR *)Value)[i] = 0;
    Ldr = Peb[3];
    Image = Ldr[1 + 8 / sizeof(void *)];
    NtDll = Image[0];
    Base = NtDll[6];
    Terminate = FindExport(Base, "NtTerminateProcess");
    FindEntry = FindExport(Base, "LdrFindEntryForAddress");
    Check(FindEntry && FindEntry(Image[6], &Module) == 0 && Module == Image);
    Check(FindEntry(Image[7], &Module) == 0 && Module == Image);
    Check(FindEntry(Base + 1, &Module) == 0 && Module == NtDll);
    Check(FindEntry(Stack, &Module) == 0x8000001a); /* STATUS_NO_MORE_ENTRIES */
    Allocate = FindExport(Base, "RtlAllocateHeap");
    Free = FindExport(Base, "RtlFreeHeap");
    Check(Peb[2] == Image[6] && Peb[6] && Allocate && Free);
    Block = Allocate(Peb[6], 0, 1024);
    Check(Block && Free(Peb[6], 0, Block));
    Check(!((ULONG_PTR)Stack & 15) && !Finalizer);
    Check((Argc == 4 || Argc == 1) && Argv[0][0] && !Argv[Argc]);
    if (Argc == 4)
    {
        Check(Equal(Argv[1], "test value"));
        Check(Equal(Argv[2], "日本語"));
        Check(!Argv[3][0]);
    }
    for (Env = Argv + Argc + 1; *Env; Env++)
    {
        if (Equal(*Env, "NTELF_TEST=環境"))
            Found = 1;
        if (Equal(*Env, "NTELF_PIPE=1"))
            Pipe = 1;
    }
    Check(Argc == 1 || Found);
    for (Aux = (ULONG_PTR *)(Env + 1); Aux[0]; Aux += 2)
    {
#ifdef TEST_RELOC
        if (Aux[0] == 0x454c)
            Tls = (ULONG *)Aux[1];
#endif
        if (Aux[0] < 32)
            Value[Aux[0]] = Aux[1];
    }
    Check(!Aux[1]);
    Query = FindExport(Base, "NtQueryVirtualMemory");
    Check(Query && !Query((void *)-1, Stack, 0, &Info, sizeof(Info), 0));
#ifdef TEST_RELOC
    Check(Info.Protect == 0x40); /* PAGE_EXECUTE_READWRITE */
    Check(Tls && !((ULONG_PTR)Tls & 63) && Tls[0] == 0x12345678 && Tls[1] == 0);
    Tls[1] = 1;
    for (i = 0; i < 3; ++i)
        Check(((const char *volatile *)Pointers)[i] == Marker + i);
    Check(!Query((void *)-1, (void *)Pointers, 0, &Info, sizeof(Info), 0));
    Check(Info.Protect == 2); /* PAGE_READONLY */
#else
    Check(Info.Protect == 4); /* PAGE_READWRITE */
#endif
    Headers = Peb[2];
    Check(Value[3] && Value[4] == PHENT && Value[5]);
#if defined(__ia64__) || defined(__aarch64__)
    Check(Value[6] >= 4096 && !(Value[6] & (Value[6] - 1)));
#else
    Check(Value[6] == 4096);
#endif
    for (i = 0; i < Value[5]; i++)
    {
        ULONG_PTR Ph = Value[3] + i * PHENT;
        if (*(ULONG *)Ph == 1 && (!FirstLoad || ((ULONG_PTR *)Ph)[2] < ((ULONG_PTR *)FirstLoad)[2]))
            FirstLoad = Ph;
        if (*(ULONG *)Ph == 3)
            Interpreted = 1;
    }
    Check(FirstLoad != 0);
    if (*(ULONG *)Headers == 0x464c457f)
    {
        ULONG_PTR ImageBase = ((ULONG_PTR *)FirstLoad)[2] & ~(Value[6] - 1);
        Check(Value[3] == (ULONG_PTR)Headers + *(ULONG_PTR *)(Headers + 24 + sizeof(void *)));
        Check(Value[5] == *(USHORT *)(Headers + (PHENT == 56 ? 56 : 44)));
        Check(Value[9] == (ULONG_PTR)Headers - ImageBase + *(ULONG_PTR *)(Headers + 24));
    }
    else
    {
        Check(Value[5] == 2 && *(ULONG *)Value[3] == 1);
        Check(((ULONG_PTR *)Value[3])[2] == (ULONG_PTR)Headers);
    }
    Check(Value[9] == (ULONG_PTR)Image[7]);
    Check(Value[25] && (*(ULONG *)Value[25] || *(ULONG *)(Value[25] + 4)));
    Check(Value[31] && *(char *)Value[31]);
    if (Value[9] != (ULONG_PTR)_start)
    {
        Check(Value[7] && Value[7] + *(ULONG_PTR *)(Value[7] + 24) == (ULONG_PTR)_start);
        return Value[9];
    }
    Check((Value[7] != 0) == Interpreted);
    if (Pipe)
    {
        static const char Text[] = "native ELF passed\n";
        WRITE_FILE Write = FindExport(Base, "NtWriteFile");
        GET_DIRECTORY Directory = FindExport(Base, "RtlGetCurrentDirectory_U");
        ULONG_PTR Io[2];
        USHORT Path[4];
        void **Params = Peb[4];
        void *Output = Params[16 / sizeof(void *) + 3];

        Check(Directory && Directory(sizeof(Path), Path) == 3 * sizeof(USHORT));
        Check(Path[1] == ':' && Path[2] == '\\');
        Check(Write && !Write(Output, 0, 0, 0, Io, Text, sizeof(Text) - 1, 0, 0));
        Check(Io[1] == sizeof(Text) - 1);
    }
    Terminate((void *)-1, 42);
    __builtin_unreachable();
}
