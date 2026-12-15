/*
 * PROJECT:     ReactOS Native Session Initialization
 * LICENSE:     BSD-2-Clause
 * PURPOSE:     Supervise the native shell and process device notifications
 */

#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#include <winreg.h>
#include <cfg.h>

#define NTOS_MODE_USER
#include <ndk/cmfuncs.h>
#include <ndk/exfuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/lpctypes.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <reactos/subsys/sm/smmsg.h>

#define INITGUID
#include <guiddef.h>
#include <libs/umpnpmgr/sysguid.h>

/* NtGetPlugPlayEvent consumes the wakeup even on a short buffer. */
#define PNP_EVENT_BUFFER_SIZE (sizeof(PLUGPLAY_EVENT_BLOCK) + UNICODE_STRING_MAX_BYTES)

static
VOID
StartDevice(
    _In_ PCWSTR DeviceId)
{
    PLUGPLAY_CONTROL_STATUS_DATA Data;
    PLUGPLAY_CONTROL_DEVICE_CONTROL_DATA Control;
    NTSTATUS Status;

    RtlInitUnicodeString(&Data.DeviceInstance, DeviceId);
    Data.Operation = PNP_GET_DEVICE_STATUS;
    Status = NtPlugPlayControl(PlugPlayControlDeviceStatus, &Data, sizeof(Data));
    if (!NT_SUCCESS(Status) || (Data.DeviceStatus & (DN_DRIVER_LOADED | DN_HAS_PROBLEM | DN_WILL_BE_REMOVED)))
        return;

    /* The kernel matches hardware and compatible IDs against the boot hive. */
    Control.DeviceInstance = Data.DeviceInstance;
    Status = NtPlugPlayControl(PlugPlayControlStartDevice, &Control, sizeof(Control));
    if (!NT_SUCCESS(Status) && Status != STATUS_NO_SUCH_DEVICE)
        DbgPrint("NTINIT: Cannot start %wZ (0x%08lx)\n", &Data.DeviceInstance, Status);
}

static
ULONG
NTAPI
PnpEventThread(
    _In_ PVOID Parameter)
{
    PPLUGPLAY_EVENT_BLOCK Event = Parameter;
    PLUGPLAY_CONTROL_USER_RESPONSE_DATA Response = {0};
    LARGE_INTEGER Delay;
    NTSTATUS Status;

    Delay.QuadPart = -10000000LL;
    for (;;)
    {
        Status = NtGetPlugPlayEvent(0, 0, Event, PNP_EVENT_BUFFER_SIZE);
        if (Status == STATUS_USER_APC)
            continue;
        if (!NT_SUCCESS(Status))
        {
            DbgPrint("NTINIT: NtGetPlugPlayEvent failed (0x%08lx)\n", Status);
            NtDelayExecution(FALSE, &Delay);
            continue;
        }

        /* Dequeue before a synchronous start can cause more bus events. */
        do
        {
            Status = NtPlugPlayControl(PlugPlayControlUserResponse, &Response, sizeof(Response));
            if (!NT_SUCCESS(Status))
            {
                DbgPrint("NTINIT: Cannot acknowledge PnP event (0x%08lx)\n", Status);
                NtDelayExecution(FALSE, &Delay);
            }
        } while (!NT_SUCCESS(Status));

        if (Event->EventCategory == DeviceInstallEvent && IsEqualGUID(&Event->EventGuid, &GUID_DEVICE_ENUMERATED))
        {
            StartDevice(Event->InstallDevice.DeviceId);
        }
    }
    UNREACHABLE;
}

static NTSTATUS NTAPI
ReadShell(
    _In_ PWSTR Name,
    _In_ ULONG Type,
    _In_ PVOID Data,
    _In_ ULONG Size,
    _In_ PVOID Context,
    _In_ PVOID EntryContext)
{
    PCWSTR Path = Data;

    if (Type != REG_SZ || Size < 2 * sizeof(WCHAR) || Size > MAXUSHORT || Size % sizeof(WCHAR) ||
        Path[Size / sizeof(WCHAR) - 1] || Path[0] != L'\\')
        return STATUS_INVALID_PARAMETER;

    return RtlCreateUnicodeString(Context, Path) ? STATUS_SUCCESS : STATUS_NO_MEMORY;
}

static
NTSTATUS
StartShell(
    _In_ HANDLE Job,
    _In_ PUNICODE_STRING Image,
    _Out_ PHANDLE Shell)
{
    UNICODE_STRING Command;
    PRTL_USER_PROCESS_PARAMETERS Parameters;
    RTL_USER_PROCESS_INFORMATION Process;
    NTSTATUS Status;

    RtlInitUnicodeString(&Command, wcsrchr(Image->Buffer, L'\\') + 1);
    Status = RtlCreateProcessParameters(&Parameters, Image, NULL, NULL, &Command, NULL, NULL, NULL, NULL, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Parameters->Flags |= RTL_USER_PROCESS_PARAMETERS_NX;
    Process.Size = sizeof(Process);
    Status =
        RtlCreateUserProcess(Image, OBJ_CASE_INSENSITIVE, Parameters, NULL, NULL, NULL, FALSE, NULL, NULL, &Process);
    RtlDestroyProcessParameters(Parameters);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = NtAssignProcessToJobObject(Job, Process.ProcessHandle);
    if (NT_SUCCESS(Status))
        Status = SmResumeUserProcess(&Process);
    else
    {
        NtTerminateProcess(Process.ProcessHandle, Status);
        NtClose(Process.ThreadHandle);
    }
    if (!NT_SUCCESS(Status))
    {
        NtClose(Process.ProcessHandle);
        return Status;
    }

    *Shell = Process.ProcessHandle;
    return STATUS_SUCCESS;
}

static
NTSTATUS
RunShell(
    _In_ PUNICODE_STRING Image,
    _Inout_ PBOOLEAN BootAccepted)
{
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION Limits = {0};
    PROCESS_BASIC_INFORMATION Info;
    NTSTATUS Status;
    HANDLE Job, Shell;

    /* Reap the entire shell process tree if either supervisor or shell dies. */
    Status = NtCreateJobObject(&Job, JOB_OBJECT_ALL_ACCESS, NULL);
    if (!NT_SUCCESS(Status))
        return Status;

    Limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    Status = NtSetInformationJobObject(Job, JobObjectExtendedLimitInformation, &Limits, sizeof(Limits));
    if (NT_SUCCESS(Status))
        Status = StartShell(Job, Image, &Shell);
    if (NT_SUCCESS(Status))
    {
        if (!*BootAccepted)
        {
            Status = NtInitializeRegistry(CM_BOOT_FLAG_ACCEPTED | 1);
            if (!NT_SUCCESS(Status) && Status != STATUS_ACCESS_DENIED)
                DbgPrint("NTINIT: Cannot accept boot (0x%08lx)\n", Status);
            *BootAccepted = TRUE;
        }

        Status = NtWaitForSingleObject(Shell, FALSE, NULL);
        if (Status == STATUS_WAIT_0)
        {
            Status = NtQueryInformationProcess(Shell, ProcessBasicInformation, &Info, sizeof(Info), NULL);
            if (NT_SUCCESS(Status))
                Status = Info.ExitStatus;
        }
        NtClose(Shell);
    }

    NtClose(Job);
    return Status;
}

VOID
NTAPI
NtProcessStartup(
    _In_ PPEB Peb)
{
    NTSTATUS Status;
    LARGE_INTEGER Delay;
    BOOLEAN BootAccepted = FALSE;
    PPLUGPLAY_EVENT_BLOCK Event;
    UNICODE_STRING Image = {0};
    RTL_QUERY_REGISTRY_TABLE Query[] = {{ReadShell, RTL_QUERY_REGISTRY_NOEXPAND, L"MinWinShell"}, {NULL}};

    RtlNormalizeProcessParams(Peb->ProcessParameters);
    RtlQueryRegistryValues(RTL_REGISTRY_CONTROL, L"Session Manager", Query, &Image, NULL);
    if (!Image.Buffer)
        RtlInitUnicodeString(&Image, L"\\SystemRoot\\System32\\ntsh.exe");

    Event = RtlAllocateHeap(Peb->ProcessHeap, 0, PNP_EVENT_BUFFER_SIZE);
    if (!Event)
    {
        NtTerminateProcess(NtCurrentProcess(), STATUS_NO_MEMORY);
        return;
    }

    Status = RtlCreateUserThread(NtCurrentProcess(), NULL, FALSE, 0, 0, 0, PnpEventThread, Event, NULL, NULL);
    if (!NT_SUCCESS(Status))
    {
        NtTerminateProcess(NtCurrentProcess(), Status);
        return;
    }

    Delay.QuadPart = -10000000LL;
    for (;;)
    {
        /* Shutdown is requested under the caller's token, never by exit code. */
        Status = RunShell(&Image, &BootAccepted);
        if (Status != STATUS_SUCCESS)
            DbgPrint("NTINIT: Restarting shell in session %lu (0x%08lx)\n", Peb->SessionId, Status);
        NtDelayExecution(FALSE, &Delay);
    }
}
