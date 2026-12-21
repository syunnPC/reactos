/* SPDX-License-Identifier: MIT */

#include <windef.h>
#include <winbase.h>

// The compiler reads the low byte directly. Leave it clear during construction.
enum { Uninitialized = 0, Initializing = 0x100, Initialized = 1 };

extern "C" int __cxa_guard_acquire(unsigned long long* guard)
{
    for (;;)
    {
        unsigned long long expected = Uninitialized;
        if (__atomic_compare_exchange_n(guard, &expected, Initializing, false,
                                        __ATOMIC_ACQUIRE, __ATOMIC_ACQUIRE))
            return 1;
        if (expected == Initialized)
            return 0;
        Sleep(1);
    }
}

extern "C" void __cxa_guard_release(unsigned long long* guard)
{
    __atomic_store_n(guard, Initialized, __ATOMIC_RELEASE);
}

extern "C" void __cxa_guard_abort(unsigned long long* guard)
{
    __atomic_store_n(guard, Uninitialized, __ATOMIC_RELEASE);
}
