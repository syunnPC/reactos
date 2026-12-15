/*
 * PROJECT:     ReactOS Native Session Initialization
 * LICENSE:     BSD-2-Clause
 * PURPOSE:     Exercise the native session supervisor in place of ntsh.exe
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/setypes.h>
#include <ntstrsafe.h>

NTSTATUS
__cdecl
_main(INT argc, PCHAR argv[], PCHAR envp[], ULONG DebugFlag)
{
    static const struct
    {
        ULONG Options;
        ULONG Response;
    } Tests[] = {
        {OptionOk, ResponseOk},
        {OptionOkNoWait, ResponseOk},
        {OptionAbortRetryIgnore, ResponseAbort},
        {OptionOkCancel, ResponseCancel},
        {OptionRetryCancel, ResponseCancel},
        {OptionYesNo, ResponseNo},
        {OptionYesNoCancel, ResponseCancel},
        {OptionCancelTryContinue, ResponseCancel}};
    ULONG i, Response;
    PROCESS_BASIC_INFORMATION Info;
    NTSTATUS Status;
    WCHAR Name[80];
    UNICODE_STRING EventName;
    OBJECT_ATTRIBUTES Attributes;
    HANDLE Event;
    BOOLEAN WasEnabled;

    if (argc != 1 || _stricmp(argv[0], "ntsh.exe") != 0)
        return STATUS_INVALID_PARAMETER;

    Status = NtIsProcessInJob(NtCurrentProcess(), NULL);
    if (Status != STATUS_PROCESS_IN_JOB)
    {
        DbgPrint("ntinit_test: shell is outside the session job (0x%08lx)\n", Status);
        return STATUS_UNSUCCESSFUL;
    }

    for (i = 0; i < RTL_NUMBER_OF(Tests); ++i)
    {
        Response = ResponseNotHandled;
        Status = NtRaiseHardError(
            STATUS_DEVICE_NOT_READY | HARDERROR_OVERRIDE_ERRORMODE, 0, 0, NULL, Tests[i].Options, &Response);
        if (!NT_SUCCESS(Status) || Response != Tests[i].Response)
        {
            DbgPrint("ntinit_test: option %lu failed (0x%08lx, response %lu)\n", Tests[i].Options, Status, Response);
            return STATUS_UNSUCCESSFUL;
        }
    }

    /* Only a second shell under the same supervisor can reopen this event. */
    Status = NtQueryInformationProcess(NtCurrentProcess(), ProcessBasicInformation, &Info, sizeof(Info), NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    RtlStringCbPrintfW(Name, sizeof(Name), L"\\NtInitTest-%p", (HANDLE)Info.InheritedFromUniqueProcessId);
    RtlInitUnicodeString(&EventName, Name);
    InitializeObjectAttributes(&Attributes, &EventName, OBJ_PERMANENT | OBJ_OPENIF, NULL, NULL);
    Status = NtCreateEvent(&Event, EVENT_ALL_ACCESS, &Attributes, NotificationEvent, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Status == STATUS_OBJECT_NAME_EXISTS)
    {
        NtMakeTemporaryObject(Event);
        NtClose(Event);
        DbgPrint("ntinit_test: hard errors and shell restart passed, requesting shutdown\n");
        Status = RtlAdjustPrivilege(SE_SHUTDOWN_PRIVILEGE, TRUE, FALSE, &WasEnabled);
        if (NT_SUCCESS(Status))
            Status = NtShutdownSystem(ShutdownPowerOff);
        DbgPrint("ntinit_test: shutdown returned 0x%08lx\n", Status);
        return Status;
    }

    NtClose(Event);
    DbgPrint("ntinit_test: simulating abnormal shell exit\n");
    return STATUS_UNSUCCESSFUL;
}
