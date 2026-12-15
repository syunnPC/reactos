/* SPDX-License-Identifier: GPL-2.0-or-later */

#include <ntdef.h>
#include <ntimage.h>

extern const UCHAR __ImageBase[];
extern void (*__CTOR_LIST__[])(void);
extern void (*__DTOR_LIST__[])(void);

static int State;

static void __attribute__((constructor(200)))
First(void)
{
    State = 1;
}

static void __attribute__((constructor))
Second(void)
{
    State *= 2;
}

static void __attribute__((destructor))
Last(void)
{
    State += 3;
}

typedef long
EVALUATE(long, double, long, long, long, long, long, long, long, long);
extern EVALUATE Evaluate;
extern EVALUATE EvaluateByOrdinal;
extern EVALUATE *__imp_Evaluate;

static long
Calculate(long A, double B, long C, long D, long E, long F, long G, long H, long I, long J)
{
    return A + (long)(B * 2) + C + D + E + F + G + H + I + J + State;
}

EVALUATE *
__delayLoadHelper2(const ULONG *Descriptor, EVALUATE **Slot)
{
    const IMAGE_DOS_HEADER *Dos = (const void *)__ImageBase;
    const IMAGE_NT_HEADERS *Nt = (const void *)(__ImageBase + Dos->e_lfanew);
    const IMAGE_DATA_DIRECTORY *Delay = &Nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DELAY_IMPORT];

    if (Delay->Size == 64 && __ImageBase + Delay->VirtualAddress == (const void *)Descriptor && Descriptor[0] == 1 &&
        __ImageBase + Descriptor[3] == (const void *)Slot && Slot == &__imp_Evaluate)
    {
        ++State;
    }
    *Slot = Calculate;
    return Calculate;
}

int
TestDelay(void)
{
    if ((ULONG_PTR)__CTOR_LIST__[0] != MAXULONG_PTR || __CTOR_LIST__[3] ||
        (ULONG_PTR)__DTOR_LIST__[0] != MAXULONG_PTR || __DTOR_LIST__[2])
        return FALSE;

    __CTOR_LIST__[2]();
    __CTOR_LIST__[1]();
    if (State != 2 || Evaluate(-1, 2.5, 3, 4, 5, 6, 7, 8, 9, 10) != 59 || __imp_Evaluate != Calculate ||
        Evaluate(1, 2.5, 3, 4, 5, 6, 7, 8, 9, 10) != 61 || EvaluateByOrdinal(2, 2.5, 3, 4, 5, 6, 7, 8, 9, 10) != 62)
        return FALSE;

    __DTOR_LIST__[1]();
    return State == 6;
}
