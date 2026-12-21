/* SPDX-License-Identifier: MIT */

#include <stdlib.h>

// Each PE image has its own CRT exit table, run on process exit or DLL detach.
extern "C"
{
    void* __dso_handle = &__dso_handle;
    void __cdecl _lock(int);
    void __cdecl _unlock(int);
}

static const int ExitLock = 8; // _EXIT_LOCK1 in startup/atonexit.c

struct Destructor
{
    void (*Function)(void*);
    void* Object;
    Destructor* Next;
};

static Destructor* Destructors;

static void RunDestructor()
{
    _lock(ExitLock);
    Destructor* entry = Destructors;
    Destructors = entry->Next;
    _unlock(ExitLock);
    entry->Function(entry->Object);
    free(entry);
}

extern "C" int __cxa_atexit(void (*function)(void*), void* object, void*)
{
    Destructor* entry = static_cast<Destructor*>(malloc(sizeof(Destructor)));
    if (!entry)
        return -1;

    // Register one callback per object to preserve ordering with C atexit calls.
    _lock(ExitLock);
    int result = atexit(RunDestructor);
    if (!result)
    {
        entry->Function = function;
        entry->Object = object;
        entry->Next = Destructors;
        Destructors = entry;
    }
    _unlock(ExitLock);
    if (result)
        free(entry);
    return result;
}
