/*
 * PROJECT:     ReactOS Linux Environment Subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Unix clocks and interval timers
 */

#include "lx.h"
#include <ndk/kefuncs.h>

#define LX_EPOCH 116444736000000000LL
#define LX_SECOND 10000000LL

typedef struct
{
    LONGLONG Seconds;
    LONGLONG Nanoseconds;
} LX_TIME64;

static LONG_PTR
ReadClock(ULONG Id, PLARGE_INTEGER Time)
{
    NTSTATUS Status;
    KERNEL_USER_TIMES Times;

    switch (Id)
    {
        case 0: /* CLOCK_REALTIME */
        case 5: /* CLOCK_REALTIME_COARSE */
            Status = NtQuerySystemTime(Time);
            if (!NT_SUCCESS(Status))
                return LxError(Status);
            Time->QuadPart -= LX_EPOCH;
            return 0;
        case 2: /* CLOCK_PROCESS_CPUTIME_ID */
        case 3: /* CLOCK_THREAD_CPUTIME_ID */
            if (Id == 2)
                Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessTimes, &Times, sizeof(Times), NULL);
            else
                Status = NtQueryInformationThread(NtCurrentThread(), ThreadTimes, &Times, sizeof(Times), NULL);
            if (!NT_SUCCESS(Status))
                return LxError(Status);
            Time->QuadPart = Times.KernelTime.QuadPart + Times.UserTime.QuadPart;
            return 0;
        case 1: /* CLOCK_MONOTONIC */
        case 4: /* CLOCK_MONOTONIC_RAW */
        case 6: /* CLOCK_MONOTONIC_COARSE */
        case 7: /* CLOCK_BOOTTIME */
            /* Interrupt time is independent of wall clock corrections and
             * shared across CPUs even when their counters are unsynchronized. */
            do
            {
                Time->HighPart = SharedUserData->InterruptTime.High1Time;
                Time->LowPart = SharedUserData->InterruptTime.LowPart;
            } while (Time->HighPart != SharedUserData->InterruptTime.High2Time);
            return 0;
        default:
            return -22;
    }
}

static LONG_PTR
StoreTime(PVOID Buffer, BOOLEAN Wide, LONGLONG Time, ULONG Scale)
{
    LX_TIME64 Value;
    Value.Seconds = Time / LX_SECOND;
    Value.Nanoseconds = Time % LX_SECOND;
    if (Value.Nanoseconds < 0)
    {
        Value.Seconds--;
        Value.Nanoseconds += LX_SECOND;
    }
    Value.Nanoseconds = Value.Nanoseconds * 100 / Scale;
    if (Wide)
        return LxCopyOut(Buffer, &Value, sizeof(Value));
    else
    {
        LONG Pair[2];
        if (Value.Seconds != (LONG)Value.Seconds)
            return -75;
        Pair[0] = (LONG)Value.Seconds;
        Pair[1] = (LONG)Value.Nanoseconds;
        return LxCopyOut(Buffer, Pair, sizeof(Pair));
    }
}

LONG_PTR
LxClock(ULONG Id, PVOID Buffer, BOOLEAN Wide, BOOLEAN Resolution)
{
    LARGE_INTEGER Time;
    ULONG Minimum, Maximum, Current;
    NTSTATUS Status;
    LONG_PTR Result = ReadClock(Id, &Time);

    if (Result)
        return Result;
    if (Resolution)
    {
        if (!Buffer)
            return 0;
        Status = NtQueryTimerResolution(&Minimum, &Maximum, &Current);
        if (!NT_SUCCESS(Status))
            return LxError(Status);
        Time.QuadPart = Current;
    }
    return StoreTime(Buffer, Wide, Time.QuadPart, 1);
}

LONG_PTR
LxGetTime(PVOID Buffer, PVOID Zone)
{
    LARGE_INTEGER Time;
    LONG_PTR Result = ReadClock(0, &Time);
    if (Result)
        return Result;
    if (Zone)
    {
        LONG Utc[2] = {0, 0};
        if (LxCopyOut(Zone, Utc, sizeof(Utc)))
            return -14;
    }
    if (!Buffer)
        return 0;
    return StoreTime(Buffer, sizeof(LONG_PTR) == 8, Time.QuadPart, 1000);
}

LONG_PTR
LxTime(LONG_PTR *Result)
{
    LARGE_INTEGER Time;
    LONG_PTR Error = ReadClock(0, &Time);
    LONG_PTR Seconds;
    if (Error)
        return Error;
    Seconds = (LONG_PTR)(Time.QuadPart / LX_SECOND);
    if (Result && LxCopyOut(Result, &Seconds, sizeof(Seconds)))
        return -14;
    return Seconds;
}

LONG_PTR
LxSleep(ULONG Id, ULONG Flags, PVOID Request, PVOID Remain, BOOLEAN Wide)
{
    LARGE_INTEGER Now, Delay, End;
    LX_TIME64 Value;
    NTSTATUS Status;
    LONG_PTR Error;

    if ((Id != 0 && Id != 1 && Id != 7) || (Flags & ~1UL))
        return -22;
    if (Wide)
    {
        if (LxCopyIn(&Value, Request, sizeof(Value)))
            return -14;
    }
    else
    {
        LONG Pair[2];
        if (LxCopyIn(Pair, Request, sizeof(Pair)))
            return -14;
        Value.Seconds = Pair[0];
        Value.Nanoseconds = Pair[1];
    }
    if (Value.Seconds < 0 || (ULONGLONG)Value.Nanoseconds >= 1000000000)
        return -22;
    if (Value.Seconds > MAXLONGLONG / LX_SECOND - 1)
        return -75;

    Delay.QuadPart = Value.Seconds * LX_SECOND + (Value.Nanoseconds + 99) / 100;
    Error = ReadClock(Id, &Now);
    if (Error)
        return Error;
    if (Flags)
    {
        if (Delay.QuadPart <= Now.QuadPart)
            return 0;
        Delay.QuadPart -= Now.QuadPart;
    }
    End.QuadPart = min(Delay.QuadPart, MAXLONGLONG - Now.QuadPart) + Now.QuadPart;
    for (;;)
    {
        Delay.QuadPart = Now.QuadPart - End.QuadPart;
        Status = LxInterrupted() ? STATUS_ALERTED : NtDelayExecution(TRUE, &Delay);
        if (Status != STATUS_ALERTED && Status != STATUS_USER_APC)
            return LxError(Status);
        Error = ReadClock(Id, &Now);
        if (Error || Now.QuadPart >= End.QuadPart)
            return Error;
        if (LxInterrupted())
        {
            if (!Flags && Remain && StoreTime(Remain, Wide, End.QuadPart - Now.QuadPart, 1))
                return -14;
            return -4;
        }
    }
}
