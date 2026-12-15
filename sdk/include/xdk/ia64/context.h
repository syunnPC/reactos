/* IA-64 register state shared by WinNT and WDM. */
#define CONTEXT_IA64                  0x00080000L
#define CONTEXT_CONTROL               (CONTEXT_IA64 | 0x01L)
#define CONTEXT_LOWER_FLOATING_POINT  (CONTEXT_IA64 | 0x02L)
#define CONTEXT_HIGHER_FLOATING_POINT (CONTEXT_IA64 | 0x04L)
#define CONTEXT_INTEGER               (CONTEXT_IA64 | 0x08L)
#define CONTEXT_DEBUG                 (CONTEXT_IA64 | 0x10L)
#define CONTEXT_IA32_CONTROL          (CONTEXT_IA64 | 0x20L)
#define CONTEXT_FLOATING_POINT        (CONTEXT_LOWER_FLOATING_POINT | CONTEXT_HIGHER_FLOATING_POINT)
#define CONTEXT_FULL                  (CONTEXT_CONTROL | CONTEXT_FLOATING_POINT | CONTEXT_INTEGER | CONTEXT_IA32_CONTROL)
#define CONTEXT_ALL                   (CONTEXT_FULL | CONTEXT_DEBUG)

#define CONTEXT_EXCEPTION_ACTIVE      0x08000000
#define CONTEXT_SERVICE_ACTIVE        0x10000000
#define CONTEXT_EXCEPTION_REQUEST     0x40000000
#define CONTEXT_EXCEPTION_REPORTING   0x80000000

#define EXCEPTION_READ_FAULT          0
#define EXCEPTION_WRITE_FAULT         1
#define EXCEPTION_EXECUTE_FAULT       2

#define STACK_ALIGN                   16
#define STACK_SCRATCH_AREA            16

typedef struct DECLSPEC_ALIGN(16) _CONTEXT
{
    $ULONG ContextFlags;
    $ULONG Fill1[3];
    ULONGLONG DbI0, DbI1, DbI2, DbI3, DbI4, DbI5, DbI6, DbI7;
    ULONGLONG DbD0, DbD1, DbD2, DbD3, DbD4, DbD5, DbD6, DbD7;

    /* f2-f31, followed by the rotating floating-point registers. */
    FLOAT128 FltS0, FltS1, FltS2, FltS3;
    FLOAT128 FltT0, FltT1, FltT2, FltT3, FltT4;
    FLOAT128 FltT5, FltT6, FltT7, FltT8, FltT9;
    FLOAT128 FltS4, FltS5, FltS6, FltS7, FltS8, FltS9, FltS10, FltS11;
    FLOAT128 FltS12, FltS13, FltS14, FltS15, FltS16, FltS17, FltS18, FltS19;
    FLOAT128 FltF32, FltF33, FltF34, FltF35, FltF36, FltF37, FltF38, FltF39;
    FLOAT128 FltF40, FltF41, FltF42, FltF43, FltF44, FltF45, FltF46, FltF47;
    FLOAT128 FltF48, FltF49, FltF50, FltF51, FltF52, FltF53, FltF54, FltF55;
    FLOAT128 FltF56, FltF57, FltF58, FltF59, FltF60, FltF61, FltF62, FltF63;
    FLOAT128 FltF64, FltF65, FltF66, FltF67, FltF68, FltF69, FltF70, FltF71;
    FLOAT128 FltF72, FltF73, FltF74, FltF75, FltF76, FltF77, FltF78, FltF79;
    FLOAT128 FltF80, FltF81, FltF82, FltF83, FltF84, FltF85, FltF86, FltF87;
    FLOAT128 FltF88, FltF89, FltF90, FltF91, FltF92, FltF93, FltF94, FltF95;
    FLOAT128 FltF96, FltF97, FltF98, FltF99, FltF100, FltF101, FltF102, FltF103;
    FLOAT128 FltF104, FltF105, FltF106, FltF107, FltF108, FltF109, FltF110, FltF111;
    FLOAT128 FltF112, FltF113, FltF114, FltF115, FltF116, FltF117, FltF118, FltF119;
    FLOAT128 FltF120, FltF121, FltF122, FltF123, FltF124, FltF125, FltF126, FltF127;
    ULONGLONG StFPSR;

    /* Static general registers r1-r31 and their NaT bits. */
    ULONGLONG IntGp, IntT0, IntT1, IntS0, IntS1, IntS2, IntS3;
    ULONGLONG IntV0, IntT2, IntT3, IntT4, IntSp, IntTeb, IntT5, IntT6;
    ULONGLONG IntT7, IntT8, IntT9, IntT10, IntT11, IntT12, IntT13, IntT14;
    ULONGLONG IntT15, IntT16, IntT17, IntT18, IntT19, IntT20, IntT21, IntT22;
    ULONGLONG IntNats;
    ULONGLONG Preds;
    ULONGLONG BrRp, BrS0, BrS1, BrS2, BrS3, BrS4, BrT0, BrT1;
    ULONGLONG ApUNAT, ApLC, ApEC, ApCCV, ApDCR;
    ULONGLONG RsPFS, RsBSP, RsBSPSTORE, RsRSC, RsRNAT;
    ULONGLONG StIPSR, StIIP, StIFS;

    /* IA-32 application state. */
    ULONGLONG StFCR, Eflag, SegCSD, SegSSD, Cflag, StFSR, StFIR, StFDR;
    ULONGLONG UNUSEDPACK;
} CONTEXT;

typedef struct _FRAME_POINTERS
{
    ULONGLONG MemoryStackFp;
    ULONGLONG BackingStoreFp;
} FRAME_POINTERS, *PFRAME_POINTERS;

typedef struct _PLABEL_DESCRIPTOR
{
    ULONGLONG EntryPoint;
    ULONGLONG GlobalPointer;
} PLABEL_DESCRIPTOR, *PPLABEL_DESCRIPTOR;

typedef struct _RUNTIME_FUNCTION
{
    $ULONG BeginAddress;
    $ULONG EndAddress;
    $ULONG UnwindInfoAddress;
} RUNTIME_FUNCTION, *PRUNTIME_FUNCTION;

typedef struct _KNONVOLATILE_CONTEXT_POINTERS
{
    ULONGLONG *IntNats, *IntS0, *IntS1, *IntS2, *IntS3;
    ULONGLONG *BrS0, *BrS1, *BrS2, *BrS3, *BrS4;
    FLOAT128 *FltS0, *FltS1, *FltS2, *FltS3, *FltS4;
    FLOAT128 *FltS5, *FltS6, *FltS7, *FltS8, *FltS9;
    FLOAT128 *FltS10, *FltS11, *FltS12, *FltS13, *FltS14;
    FLOAT128 *FltS15, *FltS16, *FltS17, *FltS18, *FltS19;
} KNONVOLATILE_CONTEXT_POINTERS, *PKNONVOLATILE_CONTEXT_POINTERS;

struct _UNWIND_HISTORY_TABLE;
struct _EXCEPTION_RECORD;

typedef struct _DISPATCHER_CONTEXT
{
    ULONGLONG ControlPc;
    ULONGLONG ImageBase;
    PRUNTIME_FUNCTION FunctionEntry;
    FRAME_POINTERS EstablisherFrame;
    ULONGLONG TargetIp;
    struct _CONTEXT *ContextRecord;
    PVOID LanguageHandler;
    PVOID HandlerData;
    struct _UNWIND_HISTORY_TABLE *HistoryTable;
    $ULONG ScopeIndex;
    struct _CONTEXT *CallerContext;
    VOID(NTAPI *UnwindFromContext)(
        FRAME_POINTERS,
        PVOID,
        struct _EXCEPTION_RECORD *,
        PVOID,
        struct _CONTEXT *,
        struct _UNWIND_HISTORY_TABLE *);
} DISPATCHER_CONTEXT, *PDISPATCHER_CONTEXT;
