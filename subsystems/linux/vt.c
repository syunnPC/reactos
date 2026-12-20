/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Session virtual console selection and process-controlled switching
 */

#define _NTSYSTEM_
#include <wchar.h>
#include "lx.h"
#include "fileabi.h"
#include "file.h"

typedef struct
{
    USHORT Active, Signal, Mask;
} VT_STATUS;

C_ASSERT(sizeof(VT_STATUS) == 6);
C_ASSERT(sizeof(LX_VT_MODE) == 8);

LONG
LxVtNumber(PCWSTR Path)
{
    ULONG Value;
    if (!Path || wcsncmp(Path, L"/dev/tty", 8) || !Path[8] || (Path[8] == '0' && Path[9]) ||
        wcsspn(Path + 8, L"0123456789") != wcslen(Path + 8) || wcslen(Path + 8) > 2)
        return -1;
    Value = _wtoi(Path + 8);
    return Value <= LX_VT_COUNT ? (LONG)Value : -1;
}

static LX_VT *
Console(ULONG Index)
{
    LX_VT *Vt = &LxSessionFiles->Console[Index - 1];
    if (!Vt->Meta)
    {
        Vt->Keyboard = 3;
        Vt->Meta = 4;
    }
    return Vt;
}

LONG
LxVtOpen(LX_FILE *File, ULONG Index)
{
    NTSTATUS Status = LxCreateState(File, 0);
    if (!NT_SUCCESS(Status))
        return LxError(Status);
    File->State->Flags = File->Flags;
    LxIpcLock();
    if (!LxSessionFiles->Active)
        LxSessionFiles->Active = 1;
    File->Socket = Index ? Index : LxSessionFiles->Active;
    ++Console(File->Socket)->Opens;
    LxIpcUnlock();
    return 0;
}

VOID
LxVtClose(LX_FILE *File)
{
    OBJECT_BASIC_INFORMATION Info;
    LxIpcLock();
    if (NT_SUCCESS(NtQueryObject(File->Shared, ObjectBasicInformation, &Info, sizeof(Info), NULL)) &&
        Info.HandleCount == 1)
        --Console(File->Socket)->Opens;
    NtClose(File->Shared);
    File->Shared = NULL;
    LxIpcUnlock();
}

static VOID
Activate(ULONG Index)
{
    LX_VT *Next = Console(Index);
    LxSessionFiles->Active = Index;
    LxSessionFiles->Pending = 0;
    if (Next->Mode.Process && LxKill(Next->Owner, Next->Mode.Acquire) == -3)
    {
        Next->Mode.Process = 0;
        Next->Graphics = 0;
    }
    LxNotify();
}

static LONG
WaitActive(ULONG Index)
{
    LX_WAIT_SET Set;
    LONG Result;

    do
    {
        LxBeginWait(&Set, TRUE);
        if (LxSessionFiles->Active == Index)
            return LxWaitSet(&Set, 0);
        LxIpcUnlock();
        Result = LxWaitSet(&Set, MAXLONGLONG);
        LxIpcLock();
    } while (!Result);
    return Result;
}

LONG
LxVtControl(LX_FILE *File, ULONG Code, PVOID Data)
{
    ULONG Value = PtrToUlong(Data), i;
    LX_VT_MODE Mode;
    VT_STATUS State = {0, 0, 1};
    LX_VT *Active, *Vt;
    LONG Result = -22;

    LxIpcLock();
    Vt = Console(File->Socket);
    State.Active = LxSessionFiles->Active;
    Active = Console(State.Active);
    switch (Code)
    {
        case 0x5600: /* VT_OPENQRY */
            for (i = 1; i <= LX_VT_COUNT && (i == State.Active || Console(i)->Opens); ++i)
                ;
            Value = i > LX_VT_COUNT ? MAXULONG : i;
            Result = FileCopyOut(Data, &Value, sizeof(Value));
            break;
        case 0x5601: /* VT_GETMODE */
            Result = FileCopyOut(Data, &Vt->Mode, sizeof(Mode));
            break;
        case 0x5602: /* VT_SETMODE */
            if (!FileCopyIn(&Mode, Data, sizeof(Mode)))
                Result = -14;
            else if (Mode.Process <= 1)
            {
                Mode.Force = 0;
                Vt->Mode = Mode;
                Vt->Owner = Mode.Process ? LxGetPid() : 0;
                if (Active == Vt)
                    LxSessionFiles->Pending = 0;
                Result = 0;
            }
            break;
        case 0x5603: /* VT_GETSTATE */
            for (i = 1; i < 16; ++i)
                if (i == State.Active || Console(i)->Opens)
                    State.Mask |= 1U << i;
            Result = FileCopyOut(Data, &State, sizeof(State));
            break;
        case 0x5605: /* VT_RELDISP */
            if (!Vt->Mode.Process)
                break;
            if (Vt != Active || !LxSessionFiles->Pending)
                Result = Value == 2 ? 0 : -22;
            else
            {
                if (Value)
                    Activate(LxSessionFiles->Pending);
                else
                    LxSessionFiles->Pending = 0;
                Result = 0;
            }
            break;
        case 0x5606: /* VT_ACTIVATE */
            if (!Value || Value > LX_VT_COUNT)
                break;
            Result = 0;
            if (Value == State.Active)
                break;
            if (Active->Mode.Process)
            {
                LxSessionFiles->Pending = Value;
                if (!LxKill(Active->Owner, Active->Mode.Release))
                    break;
                Active->Mode.Process = 0;
                Active->Graphics = 0;
            }
            if (!Active->Graphics)
                Activate(Value);
            break;
        case 0x5607: /* VT_WAITACTIVE */
            if (Value && Value <= LX_VT_COUNT)
                Result = WaitActive(Value);
            break;
        case 0x4b3a: /* KDSETMODE */
            if (Value <= 3)
            {
                Vt->Graphics = Value == 1;
                Result = 0;
            }
            break;
        case 0x4b3b: /* KDGETMODE */
            Result = FileCopyOut(Data, &Vt->Graphics, sizeof(ULONG));
            break;
        case 0x4b44: /* KDGKBMODE */
            Result = FileCopyOut(Data, &Vt->Keyboard, sizeof(ULONG));
            break;
        case 0x4b45: /* KDSKBMODE */
            if (Value <= 4)
            {
                Vt->Keyboard = Value;
                Result = 0;
            }
            break;
        case 0x4b62: /* KDGKBMETA */
            Result = FileCopyOut(Data, &Vt->Meta, sizeof(ULONG));
            break;
        case 0x4b63: /* KDSKBMETA */
            if (Value == 3 || Value == 4)
            {
                Vt->Meta = Value;
                Result = 0;
            }
            break;
        default:
            Result = -25;
    }
    LxIpcUnlock();
    return Result;
}
