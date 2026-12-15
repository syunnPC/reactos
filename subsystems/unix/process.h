/*
 * PROJECT:     ReactOS Unix subsystems
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native child supervision and argument conversion
 */

#pragma once

typedef struct _UNIX_CHILD
{
    struct _UNIX_CHILD *Next;
    HANDLE Handle;
    int Id;
    BOOLEAN Clone, Notified;
} UNIX_CHILD;

static inline VOID
UnixTrackChild(UNIX_CHILD **List, UNIX_CHILD *Child, HANDLE Handle, int Id, BOOLEAN Clone)
{
    Child->Handle = Handle;
    Child->Id = Id;
    Child->Clone = Clone;
    Child->Notified = FALSE;
    Child->Next = *List;
    *List = Child;
}

static inline VOID
UnixDiscardChildren(UNIX_CHILD **List)
{
    /* The parent's process handles are not inheritable. */
    while (*List)
    {
        UNIX_CHILD *Child = *List;
        *List = Child->Next;
        RtlFreeHeap(RtlGetProcessHeap(), 0, Child);
    }
}

static inline NTSTATUS
UnixExitStatus(HANDLE Handle)
{
    PROCESS_BASIC_INFORMATION Basic;
    NTSTATUS Status = NtQueryInformationProcess(Handle, ProcessBasicInformation, &Basic, sizeof(Basic), NULL);
    return NT_SUCCESS(Status) ? Basic.ExitStatus : Status;
}

/* Keep the original process waitable by its parent and the session manager. */
static inline DECLSPEC_NORETURN VOID
UnixRelayExit(HANDLE Process)
{
    NTSTATUS Status = NtWaitForSingleObject(Process, FALSE, NULL);
    if (NT_SUCCESS(Status))
        Status = UnixExitStatus(Process);
    NtClose(Process);
    NtTerminateProcess(NtCurrentProcess(), Status);
    RtlRaiseStatus(Status);
}

#define UNIX_WAIT_NONBLOCK 0x01
#define UNIX_WAIT_CLONE    0x02
#define UNIX_WAIT_ALL      0x04
#define UNIX_WAIT_NOTIFY   0x08

/* Unlink a terminated child. The caller owns its handle until accounting is complete. */
static inline NTSTATUS
UnixWaitChild(UNIX_CHILD **List, int Id, ULONG Flags, UNIX_CHILD **Result)
{
    UNIX_CHILD **Link, *Child;
    HANDLE Handles[MAXIMUM_WAIT_OBJECTS];
    ULONG Count;
    NTSTATUS Status;
    LARGE_INTEGER Timeout;

    for (;;)
    {
        Count = 0;
        Timeout.QuadPart = 0;
        for (Link = List; (Child = *Link); Link = &Child->Next)
        {
            if ((Flags & UNIX_WAIT_NOTIFY) && Child->Notified)
                continue;
            if (Id != -1 && Id != Child->Id)
                continue;
            if (!(Flags & UNIX_WAIT_ALL) && !!(Flags & UNIX_WAIT_CLONE) != Child->Clone)
                continue;
            Status = NtWaitForSingleObject(Child->Handle, FALSE, &Timeout);
            if (!NT_SUCCESS(Status))
                return Status;
            if (Status == STATUS_SUCCESS)
            {
                *Link = Child->Next;
                *Result = Child;
                return STATUS_SUCCESS;
            }
            if (Count < ARRAYSIZE(Handles))
                Handles[Count] = Child->Handle;
            ++Count;
        }
        if (!Count)
            return STATUS_NOT_FOUND;
        if (Flags & UNIX_WAIT_NONBLOCK)
            return STATUS_TIMEOUT;

        /* Rescan the whole list periodically if it exceeds one NT wait set. */
        Timeout.QuadPart = -100000;
        Status = NtWaitForMultipleObjects(
            min(Count, ARRAYSIZE(Handles)), Handles, WaitAny, FALSE, Count > ARRAYSIZE(Handles) ? &Timeout : NULL);
        if (!NT_SUCCESS(Status))
            return Status;
    }
}

/* Quote argv for the native command line. Environment entries retain their NULs. */
static inline NTSTATUS
UnixBuildVector(char *const Vector[], BOOLEAN Command, PWSTR *Buffer)
{
    SIZE_T Size = 2, i, Length, Slashes;
    char *Text, *Dest;
    const char *p;
    PWSTR Result;
    ULONG Bytes;
    NTSTATUS Status;

    for (i = 0; Vector && Vector[i]; ++i)
    {
        Length = strlen(Vector[i]);
        if (Size > MAXULONG - 3 || Length > (MAXULONG - Size - 3) / 2)
            return STATUS_INTEGER_OVERFLOW;
        Size += 2 * Length + 3;
    }
    Text = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Text)
        return STATUS_NO_MEMORY;
    Dest = Text;
    for (i = 0; Vector && Vector[i]; ++i)
    {
        p = Vector[i];
        if (!Command)
        {
            Length = strlen(p) + 1;
            memcpy(Dest, p, Length);
            Dest += Length;
            continue;
        }
        if (i)
            *Dest++ = ' ';
        *Dest++ = '"';
        while (*p)
        {
            for (Slashes = 0; *p == '\\'; ++p)
                ++Slashes;
            if (!*p || *p == '"')
                Slashes *= 2;
            while (Slashes--)
                *Dest++ = '\\';
            if (*p == '"')
                *Dest++ = '\\';
            if (*p)
                *Dest++ = *p++;
        }
        *Dest++ = '"';
    }
    *Dest++ = 0;
    Length = Dest - Text;
    if (Length > MAXULONG / sizeof(WCHAR))
    {
        RtlFreeHeap(RtlGetProcessHeap(), 0, Text);
        return STATUS_INTEGER_OVERFLOW;
    }
    Result = RtlAllocateHeap(RtlGetProcessHeap(), 0, Length * sizeof(WCHAR));
    Status = Result ? RtlUTF8ToUnicodeN(Result, Length * sizeof(WCHAR), &Bytes, Text, Length) : STATUS_NO_MEMORY;
    RtlFreeHeap(RtlGetProcessHeap(), 0, Text);
    if (Status != STATUS_SUCCESS)
    {
        if (Result)
            RtlFreeHeap(RtlGetProcessHeap(), 0, Result);
        return NT_SUCCESS(Status) ? STATUS_ILLEGAL_CHARACTER : Status;
    }
    *Buffer = Result;
    return STATUS_SUCCESS;
}
