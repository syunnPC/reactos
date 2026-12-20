
#pragma once

struct _SEH$$_EXCEPTION_RECORD
{
    unsigned long ExceptionCode;
    unsigned long ExceptionFlags;
    struct _EXCEPTION_RECORD *ExceptionRecord;
    void* ExceptionAddress;
    unsigned long NumberParameters;
    unsigned long long ExceptionInformation[15];
};

struct _SEH$$_EXCEPTION_POINTERS
{
    struct _SEH$$_EXCEPTION_RECORD *ExceptionRecord;
    struct _CONTEXT *ContextRecord;
};

/* Declare our global trampoline function for filter and unwinder */
__asm__(
    ".p2align 4, 0x90\n"
    ".seh_proc __seh2_global_filter_func\n"
    "__seh2_global_filter_func:\n"
    /* rax is rbp - frame-offset. Calculate the negative frame-offset */
    "\tsub %rbp, %rax\n"
    /* Save all callee-saved registers that the funclet may clobber */
    "\tpush %rbp\n"
    "\t.seh_pushreg %rbp\n"
    "\tpush %rbx\n"
    "\t.seh_pushreg %rbx\n"
    "\tpush %rdi\n"
    "\t.seh_pushreg %rdi\n"
    "\tpush %rsi\n"
    "\t.seh_pushreg %rsi\n"
    "\tpush %r12\n"
    "\t.seh_pushreg %r12\n"
    "\tpush %r13\n"
    "\t.seh_pushreg %r13\n"
    "\tpush %r14\n"
    "\t.seh_pushreg %r14\n"
    "\tpush %r15\n"
    "\t.seh_pushreg %r15\n"
    "\tsub $40, %rsp\n"
    "\t.seh_stackalloc 40\n"
    "\t.seh_endprologue\n"
    /* rdx is the original stack pointer, fix it up to be the frame pointer */
    "\tsub %rax, %rdx\n"
    /* Restore frame pointer. */
    "\tmov %rdx, %rbp\n"
    /* Actually execute the filter funclet */
    "\tjmp *%r8\n"
    "__seh2_global_filter_func_exit:\n"
    "\t.p2align 4\n"
    "\tadd $40, %rsp\n"
    "\tpop %r15\n"
    "\tpop %r14\n"
    "\tpop %r13\n"
    "\tpop %r12\n"
    "\tpop %rsi\n"
    "\tpop %rdi\n"
    "\tpop %rbx\n"
    "\tpop %rbp\n"
    "\tret\n"
    "\t.seh_endproc");

/* GCC runs this marker on every normal exit, including goto and return. */
static __inline__ __attribute__((__always_inline__)) void
__seh2_leave_try(int *scope)
{
    (void)scope;
    __asm__ __volatile__("# seh leave" : : : "memory");
}

#define _SEH2_PRAGMA_(params) _Pragma(#params)
#define _SEH2_TRY_(Id) _SEH2_TRY__(Id)
#define _SEH2_TRY__(Id)                                                             \
{                                                                                   \
    __label__ __seh2$$filter__;                                                     \
    __label__ __seh2$$begin_except__;                                               \
    _SEH2_PRAGMA_(REACTOS seh(push, Id))                                            \
    __asm__ __volatile__ goto("# seh enter " #Id                                    \
        : : : "memory" : __seh2$$filter__, __seh2$$begin_except__);                 \
    {                                                                               \
        __label__ __seh2$$leave_scope__;                                            \
        int __seh2$$scope__ __attribute__((__cleanup__(__seh2_leave_try)));

#define _SEH2_TRY _SEH2_TRY_(__COUNTER__)

#define _SEH2_EXCEPT(...)                                                                       \
__seh2$$leave_scope__: __MINGW_ATTRIB_UNUSED;                                                   \
    }                                                                                           \
    _SEH2_PRAGMA_(REACTOS seh(except))                                                          \
    if (0)                                                                                      \
    {                                                                                           \
        __label__ __seh2$$leave_scope__;                                                        \
        volatile long __MINGW_ATTRIB_UNUSED __seh2$$exception_code__;                           \
        /* Add our handlers to the list */                                                      \
        if (0)                                                                                  \
        {                                                                                       \
            /* Jump to the global filter. Tell it where the filter funclet lies */              \
            __label__ __seh2$$filter_funclet__;                                                 \
            __seh2$$filter__:                                                                   \
            __asm__ __volatile__ goto(                                                          \
                "\tleaq %l1(%%rip), %%r8\n"                                                     \
                "\tjmp __seh2_global_filter_func\n"                                             \
                : /* No output */                                                               \
                : "a"(__builtin_frame_address(0))                                               \
                : "%r8"                                                                         \
                : __seh2$$filter_funclet__);                                                    \
            /* Actually declare our filter funclet */                                           \
            struct _SEH$$_EXCEPTION_POINTERS* __seh2$$exception_ptr__;                          \
            __seh2$$filter_funclet__:                                                           \
            /* At this point, the compiler can't count on any register being valid */           \
            __asm__ __volatile__(""                                                             \
                : "=c"(__seh2$$exception_ptr__) /* First argument of the filter function */     \
                : /* No input */                                                                \
                : /* Everything */                                                              \
                "%rax", "%rbx","%rdx", "%rdi", "%rsi",                                          \
                "%r8", "%r9", "%r10", "%r11", "%r12", "%r13", "%r14", "%r15");                  \
            /* Save exception code */                                                           \
            __seh2$$exception_code__ = __seh2$$exception_ptr__->ExceptionRecord->ExceptionCode; \
            /* Actually evaluate our filter and return via eax */                               \
            long __seh2$$filter_funclet_ret = ((__VA_ARGS__));                                  \
            /* Go back to the global filter function with result in eax */                      \
            __asm__ __volatile__("jmp __seh2_global_filter_func_exit"                           \
                : /* No output */                                                               \
                : "a"(__seh2$$filter_funclet_ret));                                             \
            __builtin_unreachable();                                                            \
        }                                                                                       \
        enum                                                                                    \
        {                                                                                       \
            __seh2$$abnormal_termination__ = 0                                                  \
        };                                                                                      \
        __seh2$$begin_except__:                                                                 \
        /* The filter saved the code in this frame before unwinding. */                         \
        __asm__ __volatile__("" : "=m"(__seh2$$exception_code__) : :                            \
            "memory", "%rax", "%rbx", "%rcx", "%rdx", "%rdi", "%rsi",                            \
            "%r8", "%r9", "%r10", "%r11", "%r12", "%r13", "%r14", "%r15");

#define _SEH2_FINALLY                                                                       \
__seh2$$leave_scope__: __MINGW_ATTRIB_UNUSED;                                               \
    }                                                                                       \
    _SEH2_PRAGMA_(REACTOS seh(finally))                                                     \
    if (1)                                                                                  \
    {                                                                                       \
        __label__ __seh2$$begin_finally__;                                                  \
        __label__ __seh2$$leave_scope__;                                                    \
        int __seh2$$abnormal_termination__;                                                 \
        if (0)                                                                              \
        {                                                                                   \
            /* Jump to the global trampoline. Tell it where the unwind code really lies */  \
            __seh2$$begin_except__:                                                         \
            __seh2$$filter__: __MINGW_ATTRIB_UNUSED;                                        \
            __asm__ __volatile__ goto(                                                      \
                "\t\n"                                                                      \
                "\tleaq %l1(%%rip), %%r8\n"                                                 \
                "\tjmp __seh2_global_filter_func\n"                                         \
                : /* No output */                                                           \
                : "a"(__builtin_frame_address(0))                                           \
                : "%r8"                                                                     \
                : __seh2$$begin_finally__);                                                 \
        }                                                                                   \
                                                                                            \
        /* Zero-out rcx to indicate normal termination */                                   \
        __asm__ __volatile__("xor %%rcx, %%rcx"                                             \
            : /* No output */                                                               \
            : /* No input */                                                                \
            : /* Everything - We might come from __C_specific_handler here */               \
            "%rax", "%rbx", "%rcx", "%rdx", "%rdi", "%rsi",                                 \
            "%r8", "%r9", "%r10", "%r11", "%r12", "%r13", "%r14", "%r15");                  \
        /* Actually declare our finally funclet */                                          \
        __seh2$$begin_finally__:                                                            \
        __asm__ __volatile__(""                                                             \
            : "=c" (__seh2$$abnormal_termination__));

#define _SEH2_END                                                                   \
        __seh2$$leave_scope__: __MINGW_ATTRIB_UNUSED;                               \
        if (__seh2$$abnormal_termination__)                                         \
        {                                                                           \
            __asm__("jmp __seh2_global_filter_func_exit");                          \
            __builtin_unreachable();                                                \
        }                                                                           \
    }                                                                               \
}

#define _SEH2_GetExceptionInformation() ((struct _EXCEPTION_POINTERS*)__seh2$$exception_ptr__)
#define _SEH2_GetExceptionCode() __seh2$$exception_code__
#define _SEH2_AbnormalTermination() __seh2$$abnormal_termination__
#define _SEH2_LEAVE goto __seh2$$leave_scope__
#define _SEH2_YIELD(__stmt) __stmt
#define _SEH2_VOLATILE volatile

#undef __try // undef from GCC's stl
#define __try _SEH2_TRY
#define __except _SEH2_EXCEPT
#define __finally _SEH2_FINALLY
#define __endtry _SEH2_END
#define __leave goto __seh2$$leave_scope__
#define _exception_info() ((struct _EXCEPTION_POINTERS*)__seh2$$exception_ptr__)
#define _exception_code() __seh2$$exception_code__
#define _abnormal_termination() __seh2$$abnormal_termination__
