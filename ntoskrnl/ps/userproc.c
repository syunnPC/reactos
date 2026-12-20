/*
 * PROJECT:     ReactOS Kernel
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Creation of a user process and its initial thread
 */

#include <ntoskrnl.h>
#define NT_EMULATOR_INTERNAL
#include <reactos/emulator.h>

#define TAG_USER_PROCESS 'cUsP'
#define RT_MANIFEST 24
#define CREATEPROCESS_MANIFEST_RESOURCE_ID 1

typedef struct _PSP_CREATE_DATA
{
    PSP_USER_PROCESS_CONTEXT Context;
    RTL_IMAGE_EMULATOR Emulator;
    BOOLEAN FileOnly;
    PS_ATTRIBUTE Attributes[PsAttributeMax];
    PS_CREATE_INFO Info;
    SECTION_IMAGE_INFORMATION Image;
    UNICODE_STRING ImageName;
    PS_MEMORY_RESERVE Reserve;
    PS_STD_HANDLE_INFO StdHandles;
    PEJOB *Jobs;
    ULONG JobCount;
    RTL_USER_PROCESS_PARAMETERS Parameters;
    GROUP_AFFINITY Affinity;
    PROCESSOR_NUMBER IdealProcessor;
    CLIENT_ID ClientId;
    PVOID Teb;
} PSP_CREATE_DATA, *PPSP_CREATE_DATA;

static int __cdecl
PspCompareHandles(const void *Left, const void *Right)
{
    ULONG_PTR A = *(const ULONG_PTR *)Left;
    ULONG_PTR B = *(const ULONG_PTR *)Right;

    return (A > B) - (A < B);
}

static NTSTATUS
PspCaptureJobList(
    _Inout_ PPSP_CREATE_DATA Data,
    _In_ PPS_ATTRIBUTE Attribute,
    _In_ KPROCESSOR_MODE Mode)
{
    SIZE_T Size = Attribute->Size;
    SIZE_T Count = Size / sizeof(HANDLE);
    NTSTATUS Status;

    if (!Count || Size % sizeof(HANDLE) || Count > (1UL << HANDLE_INDEX_BITS))
        return STATUS_INVALID_PARAMETER;
    if (Mode != KernelMode)
        ProbeForRead(Attribute->ValuePtr, Size, TYPE_ALIGNMENT(HANDLE));

    /* Replace each captured handle with its reference as it is validated. */
    Data->Jobs = ExAllocatePoolWithTag(PagedPool, Size, TAG_USER_PROCESS);
    if (!Data->Jobs)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(Data->Jobs, Attribute->ValuePtr, Size);
    while (Data->JobCount < Count)
    {
        PEJOB *Job = &Data->Jobs[Data->JobCount];
        Status = ObReferenceObjectByHandle(*Job, JOB_OBJECT_ASSIGN_PROCESS, PsJobType, Mode, (PVOID *)Job, NULL);
        if (!NT_SUCCESS(Status))
            return Status;
        Data->JobCount++;
    }

    /* EPROCESS has one job link. Reject nesting before publishing membership. */
    return Count == 1 ? STATUS_SUCCESS : STATUS_ACCESS_DENIED;
}

static NTSTATUS
PspCaptureProcessAttributes(
    _Inout_ PPSP_CREATE_DATA Data,
    _In_ ULONG Flags,
    _In_ KPROCESSOR_MODE Mode)
{
    PPS_ATTRIBUTE Attribute;
    SIZE_T Size;
    ULONG Index;

    Data->IdealProcessor.Number = MAXIMUM_PROCESSORS;
    if (!Data->Attributes[PsAttributeImageName].Size)
        return STATUS_INVALID_PARAMETER;

    for (Index = 0; Index < PsAttributeMax; Index++)
    {
        Attribute = &Data->Attributes[Index];
        Size = Attribute->Size;
        if (!Size)
            continue;

        switch (Attribute->Attribute)
        {
            case PS_ATTRIBUTE_PARENT_PROCESS:
            case PS_ATTRIBUTE_TOKEN:
            case PS_ATTRIBUTE_DEBUG_OBJECT:
                if (Size != sizeof(HANDLE) || !Attribute->Value)
                    return STATUS_INVALID_PARAMETER;
                break;

            case PS_ATTRIBUTE_IMAGE_NAME:
                if (Size > UNICODE_STRING_MAX_BYTES || Size % sizeof(WCHAR))
                    return STATUS_INVALID_PARAMETER;
                if (Mode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, Size, sizeof(WCHAR));
                Data->ImageName.Length = Data->ImageName.MaximumLength = (USHORT)Size;
                Data->ImageName.Buffer = ExAllocatePoolWithTag(PagedPool, Size, TAG_USER_PROCESS);
                if (!Data->ImageName.Buffer)
                    return STATUS_INSUFFICIENT_RESOURCES;
                RtlCopyMemory(Data->ImageName.Buffer, Attribute->ValuePtr, Size);
                break;

            case PS_ATTRIBUTE_HANDLE_LIST:
                if (!(Flags & PROCESS_CREATE_FLAGS_INHERIT_HANDLES) || Size % sizeof(HANDLE))
                    return STATUS_INVALID_PARAMETER;
                if (Mode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, Size, sizeof(HANDLE));
                Data->Context.HandleCount = Size / sizeof(HANDLE);
                if (Data->Context.HandleCount > (1UL << HANDLE_INDEX_BITS))
                    return STATUS_INVALID_PARAMETER;
                Data->Context.HandleList = ExAllocatePoolWithTag(PagedPool, Size, TAG_USER_PROCESS);
                if (!Data->Context.HandleList)
                    return STATUS_INSUFFICIENT_RESOURCES;
                RtlCopyMemory(Data->Context.HandleList, Attribute->ValuePtr, Size);
                qsort(Data->Context.HandleList, Data->Context.HandleCount, sizeof(HANDLE), PspCompareHandles);
                break;

            case PS_ATTRIBUTE_JOB_LIST:
            {
                NTSTATUS Status = PspCaptureJobList(Data, Attribute, Mode);
                if (!NT_SUCCESS(Status))
                    return Status;
                break;
            }

            case PS_ATTRIBUTE_PRIORITY_CLASS:
                if (Size != sizeof(UCHAR) || !Attribute->Value ||
                    Attribute->Value > PROCESS_PRIORITY_CLASS_ABOVE_NORMAL)
                    return STATUS_INVALID_PARAMETER;
                if (Attribute->Value == PROCESS_PRIORITY_CLASS_REALTIME &&
                    !SeSinglePrivilegeCheck(SeIncreaseBasePriorityPrivilege, Mode))
                    return STATUS_PRIVILEGE_NOT_HELD;
                Data->Context.PriorityClass = (UCHAR)Attribute->Value;
                break;

            case PS_ATTRIBUTE_ERROR_MODE:
                if (Size != sizeof(ULONG))
                    return STATUS_INVALID_PARAMETER;
                break;

            case PS_ATTRIBUTE_MEMORY_RESERVE:
                if (Size != sizeof(PS_MEMORY_RESERVE))
                    return STATUS_INVALID_PARAMETER;
                if (Mode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, Size, sizeof(PVOID));
                Data->Reserve = *(PPS_MEMORY_RESERVE)Attribute->ValuePtr;
                if (!Data->Reserve.ReserveSize)
                    return STATUS_INVALID_PARAMETER;
                break;

            case PS_ATTRIBUTE_STD_HANDLE_INFO:
                if (Size != sizeof(PS_STD_HANDLE_INFO))
                    return STATUS_INVALID_PARAMETER;
                if (Mode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, Size, sizeof(ULONG));
                Data->StdHandles = *(PPS_STD_HANDLE_INFO)Attribute->ValuePtr;
                if (Data->StdHandles.StdHandleState >= PsMaxStdHandleStates || (Data->StdHandles.Flags & ~0x1f))
                    return STATUS_INVALID_PARAMETER;
                break;

            case PS_ATTRIBUTE_GROUP_AFFINITY:
                if (Size != sizeof(Data->Affinity))
                    return STATUS_INVALID_PARAMETER;
                if (Mode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, Size, TYPE_ALIGNMENT(GROUP_AFFINITY));
                Data->Affinity = *(PGROUP_AFFINITY)Attribute->ValuePtr;
                if (Data->Affinity.Group || !Data->Affinity.Mask)
                    return STATUS_INVALID_PARAMETER;
                break;

            case PS_ATTRIBUTE_IDEAL_PROCESSOR:
                if (Size != sizeof(Data->IdealProcessor))
                    return STATUS_INVALID_PARAMETER;
                if (Mode != KernelMode)
                    ProbeForRead(Attribute->ValuePtr, Size, TYPE_ALIGNMENT(PROCESSOR_NUMBER));
                Data->IdealProcessor = *(PPROCESSOR_NUMBER)Attribute->ValuePtr;
                if (Data->IdealProcessor.Group || Data->IdealProcessor.Number >= KeNumberProcessors)
                    return STATUS_INVALID_PARAMETER;
                break;

            case PS_ATTRIBUTE_IMAGE_INFO:
            case PS_ATTRIBUTE_CLIENT_ID:
            case PS_ATTRIBUTE_TEB_ADDRESS:
                if ((Index == PsAttributeImageInfo && Size != sizeof(Data->Image)) ||
                    (Index == PsAttributeClientId && Size != sizeof(Data->ClientId)) ||
                    (Index == PsAttributeTebAddress && Size != sizeof(Data->Teb)))
                    return STATUS_INVALID_PARAMETER;
                if (Mode != KernelMode)
                {
                    ProbeForWrite(Attribute->ValuePtr, Size, sizeof(PVOID));
                    if (Attribute->ReturnLength)
                        ProbeForWrite(Attribute->ReturnLength, sizeof(SIZE_T), 1);
                }
                break;

            default:
                return STATUS_INVALID_PARAMETER;
        }
    }

    Data->Context.Token = Data->Attributes[PsAttributeToken].ValuePtr;
    return STATUS_SUCCESS;
}

static NTSTATUS
PspCaptureProcessParameters(
    _Inout_ PPSP_CREATE_DATA Data,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS Source,
    _In_ KPROCESSOR_MODE Mode)
{
    PRTL_USER_PROCESS_PARAMETERS Params = &Data->Parameters;
    PWSTR End;

    if (!Source)
    {
        /* Supply the strings used during loader initialization. */
        Params->CurrentDirectory.DosPath.Buffer = (PWSTR)sizeof(*Params);
        Params->CurrentDirectory.DosPath.MaximumLength = MAX_WIN32_PATH * sizeof(WCHAR);
        Params->Length = sizeof(*Params) + Params->CurrentDirectory.DosPath.MaximumLength;
        Params->ImagePathName.Buffer = (PWSTR)(ULONG_PTR)Params->Length;
        Params->ImagePathName.Length = Data->ImageName.Length;
        Params->ImagePathName.MaximumLength = Data->ImageName.Length;
        Params->CommandLine = Params->ImagePathName;
        Params->Length += Data->ImageName.Length + sizeof(WCHAR);
        Params->MaximumLength = Params->Length;
        return STATUS_SUCCESS;
    }

    if (Mode != KernelMode)
        ProbeForRead(Source, sizeof(*Source), sizeof(PVOID));
    *Params = *Source;
    if (Params->Length < sizeof(*Params) || Params->Length > Params->MaximumLength)
        return STATUS_INVALID_PARAMETER;
    if (Mode != KernelMode)
        ProbeForRead(Source, Params->Length, sizeof(PVOID));

    if (!Params->Environment)
        return Params->EnvironmentSize ? STATUS_INVALID_PARAMETER : STATUS_SUCCESS;

    if (Params->EnvironmentSize % sizeof(WCHAR))
        return STATUS_INVALID_PARAMETER;

    if (!Params->EnvironmentSize)
    {
        /* Older callers only pass a pointer to a list of terminated strings. */
        End = Params->Environment;
        do
        {
            if (Mode != KernelMode)
                ProbeForRead(End, sizeof(WCHAR), sizeof(WCHAR));
            if (!*End && (End == Params->Environment || !End[-1]))
                break;
            ++End;
        } while (TRUE);
        Params->EnvironmentSize = (End + 1 - Params->Environment) * sizeof(WCHAR);
    }

    if (Mode != KernelMode)
        ProbeForRead(Params->Environment, Params->EnvironmentSize, sizeof(WCHAR));
    End = Params->Environment + Params->EnvironmentSize / sizeof(WCHAR);
    if (End[-1] || (End - Params->Environment > 1 && End[-2]))
        return STATUS_INVALID_PARAMETER;
    return STATUS_SUCCESS;
}

static NTSTATUS
PspRelocateProcessParameters(
    _Inout_ PRTL_USER_PROCESS_PARAMETERS Params,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS Source,
    _In_ PVOID Destination)
{
    PUNICODE_STRING Strings[] = {
        &Params->CurrentDirectory.DosPath,
        &Params->DllPath,
        &Params->ImagePathName,
        &Params->CommandLine,
        &Params->WindowTitle,
        &Params->DesktopInfo,
        &Params->ShellInfo,
        &Params->RuntimeData};
    PUNICODE_STRING String;
    ULONG Index;
    ULONG_PTR Offset;

    for (Index = 0; Index < RTL_NUMBER_OF(Strings) + RTL_MAX_DRIVE_LETTERS; ++Index)
    {
        if (Index < RTL_NUMBER_OF(Strings))
            String = Strings[Index];
        else
            String = &Params->CurrentDirectories[Index - RTL_NUMBER_OF(Strings)].DosPath;

        if (!String->Buffer && !String->MaximumLength && !String->Length)
            continue;

        Offset = (ULONG_PTR)String->Buffer;
        if (Params->Flags & RTL_USER_PROCESS_PARAMETERS_NORMALIZED)
            Offset -= (ULONG_PTR)Source;

        if (Offset < sizeof(*Params) || Offset > Params->Length || String->Length > String->MaximumLength ||
            String->Length > Params->Length - Offset || String->MaximumLength > Params->MaximumLength - Offset ||
            (String != &Params->RuntimeData && ((Offset | String->Length) & 1)))
            return STATUS_INVALID_PARAMETER;
        String->Buffer = (PWSTR)((PUCHAR)Destination + Offset);
    }
    Params->Flags |= RTL_USER_PROCESS_PARAMETERS_NORMALIZED;
    return STATUS_SUCCESS;
}

static NTSTATUS
PspDuplicateStandardHandles(
    _Inout_ PPSP_CREATE_DATA Data,
    _In_ ULONG Flags,
    _In_ KPROCESSOR_MODE Mode)
{
    PRTL_USER_PROCESS_PARAMETERS Params = &Data->Parameters;
    PHANDLE Handles[] = {&Params->StandardInput, &Params->StandardOutput, &Params->StandardError};
    PS_STD_HANDLE_INFO Info = Data->StdHandles;
    NTSTATUS Status;
    ULONG Index;
    HANDLE Handle;

    if (!(Flags & PROCESS_CREATE_FLAGS_INHERIT_HANDLES) || Data->Context.HandleList)
        Params->CurrentDirectory.Handle = NULL;

    if (!Data->Attributes[PsAttributeStdHandleInfo].Size && !(Flags & PROCESS_CREATE_FLAGS_INHERIT_HANDLES))
        Info.StdHandleState = PsAlwaysDuplicate;
    if (Info.StdHandleState == PsNeverDuplicate ||
        (Info.StdHandleState == PsRequestDuplicate && Info.StdHandleSubsystemType != Data->Image.SubSystemType))
        return STATUS_SUCCESS;

    for (Index = 0; Index < RTL_NUMBER_OF(Handles); Index++)
    {
        Handle = *Handles[Index];
        if (!Handle || (LONG_PTR)Handle < 0 ||
            (Info.StdHandleState == PsRequestDuplicate && !(Info.PseudoHandleMask & (1 << Index))))
            continue;

        Status = ObDuplicateObject(
            PsGetCurrentProcess(), Handle, Data->Context.Process, Handles[Index], 0, 0, DUPLICATE_SAME_ACCESS, Mode);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    return STATUS_SUCCESS;
}

/* The validated parameter header stays in kernel memory. Append replacement
 * strings beyond the caller's data so drive directories and runtime data
 * retain their original offsets. */
static VOID
PspCopyImageString(PUNICODE_STRING Destination, PUNICODE_STRING Source, PWSTR *Buffer)
{
    RtlInitEmptyUnicodeString(Destination, *Buffer, Source->Length + sizeof(WCHAR));
    RtlCopyUnicodeString(Destination, Source);
    *Buffer += Destination->MaximumLength / sizeof(WCHAR);
}

static NTSTATUS
PspInitializeEmulator(PPSP_CREATE_DATA Data)
{
    PEPROCESS Process = Data->Context.Process;
    NT_EMULATOR_STARTUP Startup = Data->Emulator.Startup;
    PNT_EMULATOR_INFO Info = &Startup.Info;
    PNT_EMULATOR_STARTUP Remote = NULL;
    ELF_IMAGE_INFORMATION Elf;
    PWSTR Buffer;
    SIZE_T Size;
    NTSTATUS Status;

    Info->Size = sizeof(*Info);
    Info->Version = NT_EMULATOR_VERSION;
    Info->Peb = Process->Peb;
    if (!Data->FileOnly)
    {
        Info->GuestImageBase = Process->SectionBaseAddress;
        Info->GuestImageSize = Data->Image.ImageFileSize;
        Info->GuestEntryPoint = Data->Image.TransferAddress;
        if (NT_SUCCESS(MmGetElfImageInformation(Process->SectionObject, &Elf)))
            Info->GuestImageSize = (SIZE_T)Elf.ImageSize;
    }
    Size = sizeof(Startup) + Startup.DllPath.Length + Info->RuleName.Length +
           Info->EmulatorArguments.Length + 3 * sizeof(WCHAR);
    Status = ZwAllocateVirtualMemory(NtCurrentProcess(), (PVOID *)&Remote, 0, &Size,
                                     MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return Status;
    Buffer = (PWSTR)(Remote + 1);
    PspCopyImageString(&Startup.DllPath, &Data->Emulator.Startup.DllPath, &Buffer);
    PspCopyImageString(&Info->RuleName, &Data->Emulator.Startup.Info.RuleName, &Buffer);
    PspCopyImageString(&Info->EmulatorArguments, &Data->Emulator.Startup.Info.EmulatorArguments, &Buffer);
    *Remote = Startup;
    Process->Peb->SubSystemData = Remote;
    return STATUS_SUCCESS;
}

static NTSTATUS
DECLSPEC_NOINLINE
PspInitializeProcessPeb(
    _Inout_ PPSP_CREATE_DATA Data,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS Source,
    _In_ BOOLEAN DetectManifest,
    _Out_ PRTL_USER_PROCESS_PARAMETERS *RemoteParameters)
{
    PEPROCESS Process = Data->Context.Process;
    PRTL_USER_PROCESS_PARAMETERS Params = &Data->Parameters;
    PRTL_USER_PROCESS_PARAMETERS Remote = NULL;
    ULONG_PTR EntryOffset;
    PRTL_IMAGE_EMULATOR Emulator = &Data->Emulator;
    UNICODE_STRING DllPath = RTL_CONSTANT_STRING(L"\\SystemRoot\\System32");
    ULONG Extra = 0;
    PWSTR Buffer;
    SIZE_T Size;
    NTSTATUS Status;

    Status = MmGetProcessImageInformation(Process, &Data->Image);
    if (!NT_SUCCESS(Status))
        return Status;

    if (Emulator->Startup.DllPath.Buffer)
    {
        Status = PspInitializeEmulator(Data);
        if (!NT_SUCCESS(Status))
            return Status;
        DetectManifest = FALSE;
    }
    else if (Data->Image.SubSystemType != IMAGE_SUBSYSTEM_ELF)
    {
        EntryOffset = (ULONG_PTR)Data->Image.TransferAddress - (ULONG_PTR)Process->SectionBaseAddress;
        if (!EntryOffset || EntryOffset >= Data->Image.ImageFileSize)
            return STATUS_INVALID_IMAGE_FORMAT;
    }

    if (DetectManifest && Data->Image.SubSystemType != IMAGE_SUBSYSTEM_ELF)
    {
        LDR_RESOURCE_INFO Resource = {RT_MANIFEST, CREATEPROCESS_MANIFEST_RESOURCE_ID, 0};
        PIMAGE_RESOURCE_DATA_ENTRY Entry;
        PVOID Address;
        ULONG Length;

        if (NT_SUCCESS(LdrFindResource_U(Process->SectionBaseAddress, &Resource, RESOURCE_DATA_LEVEL, &Entry)) &&
            NT_SUCCESS(LdrAccessResource(Process->SectionBaseAddress, Entry, &Address, &Length)))
        {
            ProbeForRead(Address, Length, 1);
            Data->Info.SuccessState.ManifestDetected = TRUE;
            Data->Info.SuccessState.ManifestAddress = (ULONG_PTR)Address;
            Data->Info.SuccessState.ManifestSize = Length;
        }
    }

    if (Data->Reserve.ReserveSize)
    {
        Status = ZwAllocateVirtualMemory(
            NtCurrentProcess(), &Data->Reserve.ReserveAddress, 0, &Data->Reserve.ReserveSize, MEM_RESERVE,
            PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return Status;
    }
    if (Params->Environment)
    {
        Params->Environment = NULL;
        Size = Params->EnvironmentSize;
        Status = ZwAllocateVirtualMemory(
            NtCurrentProcess(), (PVOID *)&Params->Environment, 0, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    if (Emulator->Wrapper.Buffer)
    {
        ULONG Pad = ALIGN_UP_BY(Params->Length, sizeof(WCHAR)) - Params->Length;
        Extra = Pad + Emulator->Wrapper.Length + Emulator->CommandLine.Length + 2 * sizeof(WCHAR);
        if (!Source)
            Extra += DllPath.MaximumLength;
        if (Params->MaximumLength > MAXULONG - Extra)
            return STATUS_NAME_TOO_LONG;
    }
    Size = Params->MaximumLength + Extra;
    Status = ZwAllocateVirtualMemory(
        NtCurrentProcess(), (PVOID *)&Remote, 0, &Size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    if (!NT_SUCCESS(Status))
        return Status;

    Status = PspRelocateProcessParameters(Params, Source, Remote);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Extra)
    {
        Buffer = (PWSTR)((PUCHAR)Remote + ALIGN_UP_BY(Params->Length, sizeof(WCHAR)));
        PspCopyImageString(&Params->ImagePathName, &Emulator->Wrapper, &Buffer);
        PspCopyImageString(&Params->CommandLine, &Emulator->CommandLine, &Buffer);
        if (!Source)
            PspCopyImageString(&Params->DllPath, &DllPath, &Buffer);
        Params->MaximumLength += Extra;
    }
    else if (!Source)
        RtlCopyMemory(Params->ImagePathName.Buffer, Data->ImageName.Buffer, Data->ImageName.Length);
    *Remote = *Params;
    Remote->Length = Params->Length + Extra;
    Process->Peb->ProcessParameters = Remote;
    *RemoteParameters = Remote;
    return STATUS_SUCCESS;
}

static NTSTATUS
PspInitializeUserProcess(
    _Inout_ PPSP_CREATE_DATA Data,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS Source,
    _In_ KPROCESSOR_MODE Mode,
    _In_ BOOLEAN DetectManifest)
{
    PEPROCESS Process = Data->Context.Process;
    PRTL_USER_PROCESS_PARAMETERS Params = &Data->Parameters;
    PVOID Environment = Params->Environment;
    PRTL_USER_PROCESS_PARAMETERS Remote = NULL;
    SIZE_T Copied;
    KAPC_STATE ApcState;
    _SEH2_VOLATILE NTSTATUS ExceptionCode;
    NTSTATUS Status = STATUS_SUCCESS;

    if (!ExAcquireRundownProtection(&Process->RundownProtect))
        return STATUS_PROCESS_IS_TERMINATING;

    KeStackAttachProcess(&Process->Pcb, &ApcState);
    _SEH2_TRY
    {
        Status = PspInitializeProcessPeb(Data, Source, DetectManifest, &Remote);
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        Status = ExceptionCode;
    }
    _SEH2_END;
    KeUnstackDetachProcess(&ApcState);
    ExReleaseRundownProtection(&Process->RundownProtect);

    /* Copy only the variable data. The validated header must not be reread. */
    if (NT_SUCCESS(Status) && Source && Params->Length > sizeof(*Params))
    {
        Status = MmCopyVirtualMemory(
            PsGetCurrentProcess(), Source + 1, Process, Remote + 1, Params->Length - sizeof(*Params), Mode, &Copied);
    }
    if (NT_SUCCESS(Status) && Environment)
    {
        Status = MmCopyVirtualMemory(
            PsGetCurrentProcess(), Environment, Process, Params->Environment, Params->EnvironmentSize, Mode, &Copied);
    }
    if (NT_SUCCESS(Status))
    {
        Data->Info.SuccessState.UserProcessParametersNative = (ULONG_PTR)Remote;
        Data->Info.SuccessState.CurrentParameterFlags = Params->Flags;
        Data->Info.SuccessState.PebAddressNative = (ULONG_PTR)Process->Peb;
    }
    return Status;
}

static NTSTATUS
PspReturnImageHandle(
    _In_ HANDLE KernelHandle,
    _Out_ PHANDLE UserHandle)
{
    return ObDuplicateObject(
        PsGetCurrentProcess(), KernelHandle, PsGetCurrentProcess(), UserHandle, 0, 0, DUPLICATE_SAME_ACCESS,
        KernelMode);
}

static NTSTATUS
PspCheckImageOptions(
    _Inout_ PPSP_CREATE_DATA Data,
    _In_ PPS_CREATE_INFO Input,
    _In_ KPROCESSOR_MODE Mode)
{
    UNICODE_STRING Options = RTL_CONSTANT_STRING(
        L"\\Registry\\Machine\\Software\\Microsoft\\Windows NT\\CurrentVersion\\Image File Execution Options");
    UNICODE_STRING Debugger = RTL_CONSTANT_STRING(L"Debugger");
    UNICODE_STRING Name = Data->Emulator.Wrapper.Buffer ? Data->Emulator.Wrapper : Data->ImageName;
    OBJECT_ATTRIBUTES Attributes;
    ULONG Length, Flags;
    HANDLE Root, Key;
    NTSTATUS Status;

    if (!Input->InitState.IFEODoNotPropagateKeyState)
        Data->Parameters.Flags &= ~RTL_USER_PROCESS_PARAMETERS_IMAGE_KEY_MISSING;
    if (Input->InitState.IFEOSkipDebugger && Input->InitState.IFEODoNotPropagateKeyState)
        return STATUS_SUCCESS;

    Flags = OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE;
    if (Mode == UserMode)
        Flags |= OBJ_FORCE_ACCESS_CHECK;
    InitializeObjectAttributes(&Attributes, &Options, Flags, NULL, NULL);
    Status = ZwOpenKey(&Root, KEY_ENUMERATE_SUB_KEYS, &Attributes);
    if (NT_SUCCESS(Status))
    {
        Length = Name.Length / sizeof(WCHAR);
        while (Length && Name.Buffer[Length - 1] != L'\\')
            --Length;
        Name.Buffer += Length;
        Name.Length -= Length * sizeof(WCHAR);
        Name.MaximumLength = Name.Length;
        InitializeObjectAttributes(&Attributes, &Name, Flags, Root, NULL);
        Status = ZwOpenKey(&Key, KEY_QUERY_VALUE, &Attributes);
        ZwClose(Root);
    }

    if (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_OBJECT_PATH_NOT_FOUND)
    {
        if (!Input->InitState.IFEODoNotPropagateKeyState)
            Data->Parameters.Flags |= RTL_USER_PROCESS_PARAMETERS_IMAGE_KEY_MISSING;
        return STATUS_SUCCESS;
    }
    if (!NT_SUCCESS(Status))
        return Status;

    if (!Input->InitState.IFEOSkipDebugger)
    {
        Status = ZwQueryValueKey(Key, &Debugger, KeyValuePartialInformation, NULL, 0, &Length);
        if (Status == STATUS_BUFFER_TOO_SMALL || Status == STATUS_BUFFER_OVERFLOW)
        {
            Status = PspReturnImageHandle(Key, &Data->Info.ExeName.IFEOKey);
            if (NT_SUCCESS(Status))
            {
                Data->Info.State = PsCreateFailExeName;
                Status = STATUS_OBJECT_PATH_INVALID;
            }
        }
        else if (Status == STATUS_OBJECT_NAME_NOT_FOUND)
        {
            Status = STATUS_SUCCESS;
        }
    }

    ZwClose(Key);
    return Status;
}

static VOID
PspReturnProcessAttribute(
    _In_ PPS_ATTRIBUTE Attribute,
    _In_ PVOID Buffer)
{
    if (Attribute->Size)
    {
        RtlCopyMemory(Attribute->ValuePtr, Buffer, Attribute->Size);
        if (Attribute->ReturnLength)
            *Attribute->ReturnLength = Attribute->Size;
    }
}

static NTSTATUS
DECLSPEC_NOINLINE
PspCaptureUserProcess(
    _Inout_ PPSP_CREATE_DATA Data,
    _Out_ PPS_CREATE_INFO Input,
    _Out_ PHANDLE ProcessHandle,
    _Out_ PHANDLE ThreadHandle,
    _In_ PPS_CREATE_INFO CreateInfo,
    _In_opt_ PPS_ATTRIBUTE_LIST AttributeList,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS Parameters,
    _In_ ULONG Flags,
    _In_ KPROCESSOR_MODE Mode)
{
    NTSTATUS Status;

    if (Mode != KernelMode)
    {
        ProbeForWrite(ProcessHandle, sizeof(*ProcessHandle), 1);
        ProbeForWrite(ThreadHandle, sizeof(*ThreadHandle), 1);
        ProbeForWrite(CreateInfo, sizeof(*CreateInfo), TYPE_ALIGNMENT(SIZE_T));
    }

    *Input = *CreateInfo;
    if (Input->Size != sizeof(*Input) || Input->State != PsCreateInitialState || (Input->InitState.InitFlags & 0xfff0))
        return STATUS_INVALID_PARAMETER;

    Data->Info.Size = sizeof(Data->Info);
    Status = PspCaptureAttributes(AttributeList, Mode, Data->Attributes);
    if (!NT_SUCCESS(Status))
        return Status;
    Status = PspCaptureProcessAttributes(Data, Flags, Mode);
    if (!NT_SUCCESS(Status))
        return Status;
    return PspCaptureProcessParameters(Data, Parameters, Mode);
}

static VOID
DECLSPEC_NOINLINE
PspReturnUserProcess(
    _In_ PPSP_CREATE_DATA Data,
    _Out_ PHANDLE ProcessHandle,
    _Out_ PHANDLE ThreadHandle,
    _Out_ PPS_CREATE_INFO CreateInfo,
    _In_opt_ HANDLE Process,
    _In_opt_ HANDLE Thread)
{
    PPS_ATTRIBUTE Attributes = Data->Attributes;

    if (Data->Info.State == PsCreateSuccess)
    {
        PspReturnProcessAttribute(&Attributes[PsAttributeClientId], &Data->ClientId);
        PspReturnProcessAttribute(&Attributes[PsAttributeTebAddress], &Data->Teb);
        PspReturnProcessAttribute(&Attributes[PsAttributeImageInfo], &Data->Image);
        *ProcessHandle = Process;
        *ThreadHandle = Thread;
    }
    *CreateInfo = Data->Info;
}

/*
 * @implemented
 */
static NTSTATUS
PspResolveImageEmulator(
    PPSP_CREATE_DATA Data,
    PRTL_USER_PROCESS_PARAMETERS Source,
    PHANDLE File,
    PHANDLE Section,
    ACCESS_MASK Access,
    KPROCESSOR_MODE Mode,
    NTSTATUS ImageStatus)
{
    PRTL_IMAGE_EMULATOR Emulator = &Data->Emulator;
    ULONG Attributes = OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE;
    NTSTATUS Status;

    if (Mode == UserMode)
        Attributes |= OBJ_FORCE_ACCESS_CHECK;
    Status = RtlpFindImageEmulator(*File, Attributes, Access, Emulator);
    if (Status == STATUS_NOT_FOUND)
        return ImageStatus;
    if (!NT_SUCCESS(Status))
        return Status;

    if (Emulator->Wrapper.Buffer)
    {
        if (Source)
        {
            Status = PspRelocateProcessParameters(&Data->Parameters, Source, Source);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        _SEH2_TRY
        {
            Status = RtlpEmulatorParameters(Source ? &Data->Parameters : NULL, &Data->ImageName, Emulator);
        }
        _SEH2_EXCEPT(EXCEPTION_EXECUTE_HANDLER)
        {
            Status = _SEH2_GetExceptionCode();
        }
        _SEH2_END;
        if (!NT_SUCCESS(Status))
            return Status;
        ZwClose(*File);
        *File = Emulator->File;
        Emulator->File = NULL;
        if (*Section)
            ZwClose(*Section);
    }
    else if (*Section)
    {
        /* The native loader will open the DLL after its own initialization. */
        return STATUS_SUCCESS;
    }
    else
    {
        /* A file with no SEC_IMAGE view needs a native image to establish
         * the address space. Only the normal LdrLoadDll view is executed. */
        Data->FileOnly = TRUE;
    }
    *Section = Emulator->Section;
    Emulator->Section = NULL;
    return ZwQuerySection(*Section, SectionImageInformation, &Data->Image, sizeof(Data->Image), NULL);
}

NTSTATUS
NTAPI
NtCreateUserProcess(
    _Out_ PHANDLE ProcessHandle,
    _Out_ PHANDLE ThreadHandle,
    _In_ ACCESS_MASK ProcessDesiredAccess,
    _In_ ACCESS_MASK ThreadDesiredAccess,
    _In_opt_ POBJECT_ATTRIBUTES ProcessObjectAttributes,
    _In_opt_ POBJECT_ATTRIBUTES ThreadObjectAttributes,
    _In_ ULONG ProcessFlags,
    _In_ ULONG ThreadFlags,
    _In_opt_ PRTL_USER_PROCESS_PARAMETERS ProcessParameters,
    _Inout_ PPS_CREATE_INFO CreateInfo,
    _In_opt_ PPS_ATTRIBUTE_LIST AttributeList)
{
    KPROCESSOR_MODE Mode = ExGetPreviousMode();
    PPSP_CREATE_DATA Data;
    PPS_ATTRIBUTE Attributes;
    OBJECT_ATTRIBUTES ObjectAttributes;
    IO_STATUS_BLOCK IoStatus;
    PS_CREATE_INFO Input = {0};
    HANDLE File = NULL, Section = NULL, Process = NULL, Thread = NULL;
    HANDLE UserFile = NULL, UserSection = NULL, Parent;
    PETHREAD InitialThread = NULL;
    PVOID StartRoutine;
    BOOLEAN Emulated;
    _SEH2_VOLATILE NTSTATUS ExceptionCode;
    NTSTATUS Status;
    PAGED_CODE();

    if (ProcessFlags & ~(PROCESS_CREATE_FLAGS_BREAKAWAY | PROCESS_CREATE_FLAGS_NO_DEBUG_INHERIT |
                         PROCESS_CREATE_FLAGS_INHERIT_HANDLES | PROCESS_CREATE_FLAGS_SUSPENDED) ||
        ThreadFlags & ~(THREAD_CREATE_FLAGS_CREATE_SUSPENDED | THREAD_CREATE_FLAGS_HIDE_FROM_DEBUGGER))
        return STATUS_INVALID_PARAMETER;

    Data = ExAllocatePoolWithTag(PagedPool, sizeof(*Data), TAG_USER_PROCESS);
    if (!Data)
        return STATUS_INSUFFICIENT_RESOURCES;
    RtlZeroMemory(Data, sizeof(*Data));
    Attributes = Data->Attributes;

    _SEH2_TRY
    {
        Status = PspCaptureUserProcess(
            Data, &Input, ProcessHandle, ThreadHandle, CreateInfo, AttributeList, ProcessParameters, ProcessFlags,
            Mode);
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        Status = ExceptionCode;
    }
    _SEH2_END;
    if (!NT_SUCCESS(Status))
        goto ReturnInfo;

    InitializeObjectAttributes(
        &ObjectAttributes, &Data->ImageName,
        OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE | (Mode == UserMode ? OBJ_FORCE_ACCESS_CHECK : 0), NULL, NULL);
    Status = ZwOpenFile(
        &File, FILE_EXECUTE | FILE_READ_DATA | SYNCHRONIZE | Input.InitState.AdditionalFileAccess, &ObjectAttributes,
        &IoStatus, FILE_SHARE_READ | FILE_SHARE_DELETE, FILE_NON_DIRECTORY_FILE | FILE_SYNCHRONOUS_IO_NONALERT);
    if (!NT_SUCCESS(Status))
    {
        Data->Info.State = PsCreateFailOnFileOpen;
        goto ReturnInfo;
    }

    InitializeObjectAttributes(&ObjectAttributes, NULL, OBJ_KERNEL_HANDLE, NULL, NULL);
    Status = ZwCreateSection(
        &Section, SECTION_QUERY | SECTION_MAP_READ | SECTION_MAP_EXECUTE, &ObjectAttributes, NULL, PAGE_EXECUTE,
        SEC_IMAGE, File);
    if (NT_SUCCESS(Status))
    {
        Status = ZwQuerySection(Section, SectionImageInformation, &Data->Image, sizeof(Data->Image), NULL);
        if (!NT_SUCCESS(Status))
            goto ReturnInfo;
        if (Data->Image.Machine != IMAGE_FILE_MACHINE_NATIVE)
            Status = STATUS_INVALID_IMAGE_FORMAT;
    }
    if (Status == STATUS_INVALID_IMAGE_FORMAT || Status == STATUS_INVALID_IMAGE_NOT_MZ ||
        Status == STATUS_INVALID_IMAGE_PROTECT || Status == STATUS_INVALID_IMAGE_WIN_32 ||
        Status == STATUS_INVALID_IMAGE_WIN_64)
    {
        Status = PspResolveImageEmulator(Data, ProcessParameters, &File, &Section,
                                         Input.InitState.AdditionalFileAccess, Mode, Status);
    }
    if (!NT_SUCCESS(Status))
    {
        if (Section || Status == STATUS_INVALID_IMAGE_WIN_64 || Status == STATUS_INVALID_IMAGE_WIN_32)
        {
            Data->Info.State = PsCreateFailMachineMismatch;
            goto ReturnInfo;
        }
        Data->Info.State = PsCreateFailOnSectionCreate;
        if (NT_SUCCESS(PspReturnImageHandle(File, &UserFile)))
            Data->Info.FailSection.FileHandle = UserFile;
        goto ReturnInfo;
    }

    Emulated = Data->Emulator.Startup.DllPath.Buffer != NULL;
    if ((!Data->FileOnly && (!Data->Image.TransferAddress ||
         !(Data->Image.ImageCharacteristics & IMAGE_FILE_EXECUTABLE_IMAGE) ||
         (Data->Image.ImageCharacteristics & IMAGE_FILE_DLL))) ||
        (Data->Image.ImageCharacteristics & Input.InitState.ProhibitedImageCharacteristics))
    {
        Data->Info.State = PsCreateFailExeFormat;
        Data->Info.ExeFormat.DllCharacteristics = Data->Image.DllCharacteristics;
        Status = STATUS_INVALID_IMAGE_FORMAT;
        goto ReturnInfo;
    }

    Status = PspCheckImageOptions(Data, &Input, Mode);
    if (!NT_SUCCESS(Status))
        goto ReturnInfo;

    Parent = Attributes[PsAttributeParentProcess].ValuePtr;
    Status = PspCreateProcess(
        &Process, ProcessDesiredAccess, ProcessObjectAttributes, Parent ? Parent : NtCurrentProcess(),
        ProcessFlags & ~PROCESS_CREATE_FLAGS_SUSPENDED, Section, Attributes[PsAttributeDebugObject].ValuePtr, NULL,
        FALSE, &Data->Context);
    if (!NT_SUCCESS(Status))
        goto ReturnInfo;

    if (Data->JobCount)
    {
        PEJOB Job = Data->Jobs[0];
        if (Job->SessionId != PsGetProcessSessionId(Data->Context.Process))
        {
            Status = STATUS_ACCESS_DENIED;
            goto ReturnInfo;
        }
        Status = PspAssignProcessToJob(Data->Context.Process, Job);
        if (!NT_SUCCESS(Status))
            goto ReturnInfo;
    }

    if (Attributes[PsAttributeErrorMode].Size)
    {
        ULONG ErrorMode = (ULONG)Attributes[PsAttributeErrorMode].Value;
        Data->Context.Process->DefaultHardErrorProcessing = ErrorMode;
        KeSetAutoAlignmentProcess(&Data->Context.Process->Pcb, BooleanFlagOn(ErrorMode, SEM_NOALIGNMENTFAULTEXCEPT));
    }

    if (Emulated)
    {
        Status = ObDuplicateObject(PsGetCurrentProcess(), File, Data->Context.Process,
                                   &Data->Emulator.Startup.Info.GuestFileHandle,
                                   FILE_READ_DATA | FILE_EXECUTE | SYNCHRONIZE, 0, 0, KernelMode);
        if (!NT_SUCCESS(Status))
            goto ReturnInfo;
    }

    Status = PspDuplicateStandardHandles(Data, ProcessFlags, Mode);
    if (!NT_SUCCESS(Status))
        goto ReturnInfo;
    Status = PspInitializeUserProcess(Data, ProcessParameters, Mode, Input.InitState.DetectManifest);
    if (Status == STATUS_INVALID_IMAGE_FORMAT)
    {
        Data->Info.State = PsCreateFailExeFormat;
        Data->Info.ExeFormat.DllCharacteristics = Data->Image.DllCharacteristics;
        goto ReturnInfo;
    }
    if (!NT_SUCCESS(Status))
        goto ReturnInfo;

    Status = PspReturnImageHandle(File, &UserFile);
    if (!NT_SUCCESS(Status))
        goto ReturnInfo;
    Status = PspReturnImageHandle(Section, &UserSection);
    if (!NT_SUCCESS(Status))
        goto ReturnInfo;

    StartRoutine = Data->Image.TransferAddress;
    if (Emulated)
    {
        /* Never install a guest PC as a native thread start routine. */
        Status = RtlpFindExportedRoutineByName(PspSystemDllBase, "RtlExitUserThread", &StartRoutine,
                                               NULL, STATUS_PROCEDURE_NOT_FOUND);
        if (!NT_SUCCESS(Status))
            goto ReturnInfo;
    }

    /* Publish the results before allowing the initial thread to run. */
    Status = PspCreateUserThread(
        &Thread, ThreadDesiredAccess, ThreadObjectAttributes, Data->Context.Process, StartRoutine,
        Data->Context.Process->Peb, ThreadFlags | THREAD_CREATE_FLAGS_CREATE_SUSPENDED,
        Emulated ? 0 : Data->Image.ZeroBits, Emulated ? PAGE_SIZE : Data->Image.CommittedStackSize,
        Emulated ? 0x100000 : Data->Image.MaximumStackSize, &Data->ClientId, &Data->Teb,
        Data->Affinity.Mask, Data->IdealProcessor.Number);
    if (!NT_SUCCESS(Status))
    {
        Thread = NULL;
        goto ReturnInfo;
    }

    if (!(ThreadFlags & THREAD_CREATE_FLAGS_CREATE_SUSPENDED) && !(ProcessFlags & PROCESS_CREATE_FLAGS_SUSPENDED))
    {
        Status = PsLookupThreadByThreadId(Data->ClientId.UniqueThread, &InitialThread);
        if (!NT_SUCCESS(Status))
            goto ReturnInfo;
    }

    Data->Info.State = PsCreateSuccess;
    Data->Info.SuccessState.FileHandle = UserFile;
    Data->Info.SuccessState.SectionHandle = UserSection;

ReturnInfo:
    if (Data->Info.State == PsCreateInitialState)
    {
        /* Only return an initial-state record on request. Discard partial
         * success data, including addresses in a failed process. */
        if (!Data->Info.Size || !Input.InitState.WriteOutputOnExit)
            goto Cleanup;
        RtlZeroMemory(&Data->Info, sizeof(Data->Info));
        Data->Info.Size = sizeof(Data->Info);
    }
    _SEH2_TRY
    {
        PspReturnUserProcess(Data, ProcessHandle, ThreadHandle, CreateInfo, Process, Thread);
    }
    _SEH2_EXCEPT((ExceptionCode = _SEH2_GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER))
    {
        Status = ExceptionCode;
        _SEH2_YIELD(goto Cleanup);
    }
    _SEH2_END;

    /* Failure records can also transfer ownership of a handle to the caller. */
    if (Data->Info.State == PsCreateFailOnSectionCreate)
        UserFile = NULL;
    else if (Data->Info.State == PsCreateFailExeName)
        Data->Info.ExeName.IFEOKey = NULL;

    if (NT_SUCCESS(Status) && InitialThread)
        PsResumeThread(InitialThread, NULL);

Cleanup:
    if (!NT_SUCCESS(Status))
    {
        if (Data->Context.Process && PsTerminateProcess(Data->Context.Process, Status) == STATUS_NOTHING_TO_TERMINATE &&
            !Data->Context.Process->ProcessExiting)
        {
            /* No last thread will issue the matching exit notification. */
            PspRunCreateProcessNotifyRoutines(Data->Context.Process, FALSE);
        }
        if (Data->Info.State == PsCreateFailExeName && Data->Info.ExeName.IFEOKey)
            ObCloseHandle(Data->Info.ExeName.IFEOKey, Mode);
        if (Thread)
            ObCloseHandle(Thread, Mode);
        if (Process)
            ObCloseHandle(Process, Mode);
        if (UserSection)
            ObCloseHandle(UserSection, Mode);
        if (UserFile)
            ObCloseHandle(UserFile, Mode);
    }
    if (InitialThread)
        ObDereferenceObject(InitialThread);
    if (Data->Context.Process)
        ObDereferenceObject(Data->Context.Process);
    if (Section)
        ZwClose(Section);
    if (File)
        ZwClose(File);
    RtlpFreeImageEmulator(&Data->Emulator);
    if (Data->Jobs)
    {
        while (Data->JobCount)
        {
            Data->JobCount--;
            ObDereferenceObject(Data->Jobs[Data->JobCount]);
        }
        ExFreePoolWithTag(Data->Jobs, TAG_USER_PROCESS);
    }
    if (Data->Context.HandleList)
        ExFreePoolWithTag(Data->Context.HandleList, TAG_USER_PROCESS);
    if (Data->ImageName.Buffer)
        ExFreePoolWithTag(Data->ImageName.Buffer, TAG_USER_PROCESS);
    ExFreePoolWithTag(Data, TAG_USER_PROCESS);
    return Status;
}
