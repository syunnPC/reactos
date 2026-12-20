/* SPDX-License-Identifier: MIT */
#pragma once

__INTRIN_INLINE void *
_rdteb(void)
{
    void *Teb;
    __asm__ __volatile__("mov %0 = r13" : "=r" (Teb));
    return Teb;
}

__INTRIN_INLINE void
__yield(void)
{
    __asm__ __volatile__("hint @pause");
}

__INTRIN_INLINE void
__mf(void)
{
    __asm__ __volatile__("mf" ::: "memory");
}

__INTRIN_INLINE void __cdecl
_disable(void)
{
    __asm__ __volatile__("rsm psr.i;; srlz.d;;" ::: "memory");
}

__INTRIN_INLINE void __cdecl
_enable(void)
{
    __asm__ __volatile__("ssm psr.i;; srlz.d;;" ::: "memory");
}

__INTRIN_INLINE void __cdecl
__debugbreak(void)
{
    __asm__ __volatile__("break.i 0;;" ::: "memory");
}

__declspec(noreturn)
__INTRIN_INLINE void
__fastfail(unsigned int Code)
{
    /* The break handler receives the unsigned failure code in r8. */
    __asm__ __volatile__("zxt4 r8 = %0;;\n\tbreak.i 0x100029;;"
                         : : "r" (Code) : "r8", "memory");
    __builtin_unreachable();
}

#define _ReturnAddress() __builtin_return_address(0)
#define _ReadWriteBarrier() __asm__ __volatile__("" ::: "memory")
#define _ReadBarrier() _ReadWriteBarrier()
#define _WriteBarrier() _ReadWriteBarrier()

#define IA64_INTERLOCKED_OP(Name, Type, Op, Order) \
    __INTRIN_INLINE Type Name(Type volatile *Target, Type Value) \
    { \
        return Op(Target, Value, Order); \
    }

#define IA64_INTERLOCKED_UNIT(Name, Type, Op, Order) \
    __INTRIN_INLINE Type Name(Type volatile *Target) \
    { \
        return Op(Target, 1, Order); \
    }

#define IA64_COMPARE_EXCHANGE(Name, Type, Order, Failure) \
    __INTRIN_INLINE Type Name(Type volatile *Target, Type Value, Type Comparand) \
    { \
        __atomic_compare_exchange_n(Target, &Comparand, Value, 0, Order, Failure); \
        return Comparand; \
    }

#define IA64_INTERLOCKED(Type, Suffix, Order, Failure) \
    IA64_INTERLOCKED_OP(_InterlockedAnd##Suffix, Type, __atomic_fetch_and, Order) \
    IA64_INTERLOCKED_OP(_InterlockedOr##Suffix, Type, __atomic_fetch_or, Order) \
    IA64_INTERLOCKED_OP(_InterlockedXor##Suffix, Type, __atomic_fetch_xor, Order) \
    IA64_INTERLOCKED_OP(_InterlockedExchange##Suffix, Type, __atomic_exchange_n, Order) \
    IA64_INTERLOCKED_OP(_InterlockedExchangeAdd##Suffix, Type, __atomic_fetch_add, Order) \
    IA64_INTERLOCKED_OP(_InterlockedAdd##Suffix, Type, __atomic_add_fetch, Order) \
    IA64_INTERLOCKED_UNIT(_InterlockedIncrement##Suffix, Type, __atomic_add_fetch, Order) \
    IA64_INTERLOCKED_UNIT(_InterlockedDecrement##Suffix, Type, __atomic_sub_fetch, Order) \
    IA64_COMPARE_EXCHANGE(_InterlockedCompareExchange##Suffix, Type, Order, Failure)

#define IA64_INTERLOCKED_SET(Suffix, Order, Failure) \
    IA64_INTERLOCKED(char, 8##Suffix, Order, Failure) \
    IA64_INTERLOCKED(short, 16##Suffix, Order, Failure) \
    IA64_INTERLOCKED(long, Suffix, Order, Failure) \
    IA64_INTERLOCKED(__int64, 64##Suffix, Order, Failure) \
    IA64_INTERLOCKED_OP(_InterlockedExchangePointer##Suffix, void *, __atomic_exchange_n, Order) \
    IA64_COMPARE_EXCHANGE(_InterlockedCompareExchangePointer##Suffix, void *, Order, Failure)

IA64_INTERLOCKED_SET(, __ATOMIC_SEQ_CST, __ATOMIC_SEQ_CST)
IA64_INTERLOCKED_SET(_acq, __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE)
IA64_INTERLOCKED_SET(_rel, __ATOMIC_RELEASE, __ATOMIC_RELAXED)
IA64_INTERLOCKED_SET(_nf, __ATOMIC_RELAXED, __ATOMIC_RELAXED)

#undef IA64_INTERLOCKED_SET
#undef IA64_INTERLOCKED
#undef IA64_COMPARE_EXCHANGE
#undef IA64_INTERLOCKED_UNIT
#undef IA64_INTERLOCKED_OP

#define IA64_BIT_SCAN(Name, Type, IndexOfBit) \
    __INTRIN_INLINE unsigned char Name(unsigned long *Index, Type Mask) \
    { \
        if (!Mask) \
            return 0; \
        *Index = (IndexOfBit); \
        return 1; \
    }

IA64_BIT_SCAN(_BitScanForward, unsigned long, __builtin_ctzl(Mask))
IA64_BIT_SCAN(_BitScanReverse, unsigned long, 31 - __builtin_clzl(Mask))
IA64_BIT_SCAN(_BitScanForward64, unsigned __int64, __builtin_ctzll(Mask))
IA64_BIT_SCAN(_BitScanReverse64, unsigned __int64, 63 - __builtin_clzll(Mask))

#undef IA64_BIT_SCAN

#define IA64_BIT_TEST(Type, Bits, Suffix, Order) \
    __INTRIN_INLINE unsigned char _interlockedbittestandset##Suffix(Type volatile *Target, Type Bit) \
    { \
        unsigned Type Mask = (unsigned Type)1 << (Bit & (Bits - 1)); \
        return (__atomic_fetch_or(&Target[Bit / Bits], Mask, Order) & Mask) != 0; \
    } \
    __INTRIN_INLINE unsigned char _interlockedbittestandreset##Suffix(Type volatile *Target, Type Bit) \
    { \
        unsigned Type Mask = (unsigned Type)1 << (Bit & (Bits - 1)); \
        return (__atomic_fetch_and(&Target[Bit / Bits], ~Mask, Order) & Mask) != 0; \
    }

IA64_BIT_TEST(long, 32, , __ATOMIC_SEQ_CST)
IA64_BIT_TEST(long, 32, _acq, __ATOMIC_ACQUIRE)
IA64_BIT_TEST(long, 32, _rel, __ATOMIC_RELEASE)
IA64_BIT_TEST(long, 32, _nf, __ATOMIC_RELAXED)
IA64_BIT_TEST(__int64, 64, 64, __ATOMIC_SEQ_CST)
IA64_BIT_TEST(__int64, 64, 64_acq, __ATOMIC_ACQUIRE)
IA64_BIT_TEST(__int64, 64, 64_rel, __ATOMIC_RELEASE)
IA64_BIT_TEST(__int64, 64, 64_nf, __ATOMIC_RELAXED)

#undef IA64_BIT_TEST

__INTRIN_INLINE unsigned char __cdecl
_rotr8(unsigned char Value, unsigned char Shift)
{
    unsigned int Count = Shift & 7;
    return (unsigned char)((Value >> Count) | (Value << ((8 - Count) & 7)));
}

__INTRIN_INLINE unsigned int __cdecl
_rotl(unsigned int Value, int Shift)
{
    unsigned int Count = (unsigned int)Shift & 31;
    return (Value << Count) | (Value >> ((32 - Count) & 31));
}

__INTRIN_INLINE unsigned short __cdecl
_byteswap_ushort(unsigned short Value)
{
    return __builtin_bswap16(Value);
}

__INTRIN_INLINE unsigned long __cdecl
_byteswap_ulong(unsigned long Value)
{
    return __builtin_bswap32(Value);
}

__INTRIN_INLINE unsigned __int64 __cdecl
_byteswap_uint64(unsigned __int64 Value)
{
    return __builtin_bswap64(Value);
}
