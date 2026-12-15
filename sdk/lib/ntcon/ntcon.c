/*
 * PROJECT:     ReactOS Native Console
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native console devices and standard streams
 */

#include "ntconp.h"
#if defined(_M_ARM64) || defined(_M_IA64)
#include <cportlib/uartinfo.h>
#endif

NTSTATUS NTAPI
RtlUnicodeToUTF8N(
    PCHAR Destination,
    ULONG Capacity,
    PULONG Written,
    PCWSTR Source,
    ULONG Length);

typedef struct _CONSOLE
{
    HANDLE Input;
    HANDLE Output;
    DEVICE_TYPE InputType;
    DEVICE_TYPE OutputType;
    HANDLE OwnedSerial;
    HANDLE OwnedScreen;
    HANDLE OwnedKeyboard;
    KEY_STATE Keys;
    BOOLEAN LegacyScreen;
    BOOLEAN LastWasCr;
    BOOLEAN SkipLf;
    BOOLEAN StartOfInput;
    BOOLEAN HasByte;
    UCHAR Byte;
    WCHAR LowSurrogate;
    WCHAR HighSurrogate;
} CONSOLE;

static CONSOLE Console;

static NTSTATUS
OpenDevice(
    _Out_ PHANDLE Handle,
    _In_ PCWSTR Path,
    _In_ ACCESS_MASK Access,
    _In_ ULONG Share)
{
    UNICODE_STRING Name;
    OBJECT_ATTRIBUTES Attributes;
    IO_STATUS_BLOCK IoStatus;

    RtlInitUnicodeString(&Name, Path);
    InitializeObjectAttributes(&Attributes, &Name, OBJ_CASE_INSENSITIVE, NULL, NULL);
    return NtOpenFile(Handle, Access | SYNCHRONIZE, &Attributes, &IoStatus, Share, FILE_SYNCHRONOUS_IO_NONALERT);
}

static NTSTATUS
FinishIo(
    _In_ HANDLE Handle,
    _In_ NTSTATUS Status,
    _In_ PIO_STATUS_BLOCK IoStatus)
{
    if (Status != STATUS_PENDING)
        return Status;

    Status = NtWaitForSingleObject(Handle, FALSE, NULL);
    return NT_SUCCESS(Status) ? IoStatus->Status : Status;
}

static NTSTATUS
ControlDevice(
    _In_ HANDLE Handle,
    _In_ ULONG Code,
    _In_opt_ PVOID Input,
    _In_ ULONG InputSize,
    _Out_opt_ PVOID Output,
    _In_ ULONG OutputSize)
{
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    Status = NtDeviceIoControlFile(Handle, NULL, NULL, NULL, &IoStatus, Code, Input, InputSize, Output, OutputSize);
    return FinishIo(Handle, Status, &IoStatus);
}

static ULONG
ParsePort(
    _In_ PCWSTR Start,
    _In_ PCWSTR End)
{
    ULONG Port = 0;
    ULONG Digit;

    while (Start < End)
    {
        Digit = *Start++ - L'0';
        if (Digit > 9 || Port > (MAXULONG - Digit) / 10)
            return 0;
        Port = Port * 10 + Digit;
    }
    return Port;
}

static NTSTATUS NTAPI
ReadSettings(
    _In_ PWSTR ValueName,
    _In_ ULONG Type,
    _In_ PVOID Data,
    _In_ ULONG Size,
    _In_ PVOID Context,
    _In_ PVOID EntryContext)
{
    PCWSTR Start, Ptr = Data, End = Ptr + Size / sizeof(WCHAR);
    SIZE_T Length;
    ULONG Port = 0;
#ifdef _M_IA64
    ULONG DebugPort = DEFAULT_DEBUG_PORT;
#elif defined(_M_ARM64)
    ULONG DebugPort = 0;
#else
    ULONG DebugPort = 1;
#endif
    static const WCHAR SerialOption[] = L"MINWINCONSOLE=COM";
    static const WCHAR DebugOption[] = L"DEBUGPORT=COM";
    static const WCHAR KeyboardOption[] = L"MINWINKEYBOARD=";

    if (Type != REG_SZ)
        return STATUS_SUCCESS;

    while (Ptr < End && *Ptr)
    {
        if (*Ptr == L' ' || *Ptr == L'\t' || *Ptr == L'/')
        {
            ++Ptr;
            continue;
        }
        Start = Ptr;
        while (Ptr < End && *Ptr && *Ptr != L' ' && *Ptr != L'\t' && *Ptr != L'/')
            ++Ptr;
        Length = Ptr - Start;
        if (Length >= RTL_NUMBER_OF(SerialOption) && !_wcsnicmp(Start, SerialOption, RTL_NUMBER_OF(SerialOption) - 1))
            Port = ParsePort(Start + RTL_NUMBER_OF(SerialOption) - 1, Ptr);
        else if (Length >= RTL_NUMBER_OF(DebugOption) && !_wcsnicmp(Start, DebugOption, RTL_NUMBER_OF(DebugOption) - 1))
            DebugPort = ParsePort(Start + RTL_NUMBER_OF(DebugOption) - 1, Ptr);
        else if (
            Length >= RTL_NUMBER_OF(KeyboardOption) &&
            !_wcsnicmp(Start, KeyboardOption, RTL_NUMBER_OF(KeyboardOption) - 1))
        {
            Start += RTL_NUMBER_OF(KeyboardOption) - 1;
            NtConSetLayoutOption(&Console.Keys, Start, Ptr - Start);
        }
    }
#ifdef _M_IA64
    /* /NODEBUG also overrides an explicit /DEBUGPORT. */
    if (!SharedUserData->KdDebuggerEnabled)
        DebugPort = 0;
#endif
    if (Port != DebugPort)
        *(PULONG)Context = Port;

    return STATUS_SUCCESS;
}

static NTSTATUS
OpenSerial(
    _In_ ULONG Port)
{
    WCHAR Name[RTL_NUMBER_OF(L"\\??\\COM4294967295")];
    SERIAL_BAUD_RATE Baud = {115200};
    SERIAL_LINE_CONTROL Line = {STOP_BIT_1, NO_PARITY, 8};
    SERIAL_TIMEOUTS Timeouts = {0};
    NTSTATUS Status;

    _snwprintf(Name, RTL_NUMBER_OF(Name), L"\\??\\COM%lu", Port);
    Status = OpenDevice(&Console.OwnedSerial, Name, GENERIC_READ | GENERIC_WRITE, 0);
    if (!NT_SUCCESS(Status))
        return Status;

#if defined(_M_ARM64) || defined(_M_IA64)
    /* The firmware console retains its boot-time line configuration. */
    if (Port != DEFAULT_DEBUG_PORT)
#endif
    {
        Status = ControlDevice(Console.OwnedSerial, IOCTL_SERIAL_SET_BAUD_RATE, &Baud, sizeof(Baud), NULL, 0);
        if (NT_SUCCESS(Status))
            Status = ControlDevice(Console.OwnedSerial, IOCTL_SERIAL_SET_LINE_CONTROL, &Line, sizeof(Line), NULL, 0);
    }
    if (NT_SUCCESS(Status))
    {
        /* Distinguish a single Escape press from a terminal key sequence. */
        Timeouts.ReadTotalTimeoutConstant = 100;
        Status = ControlDevice(Console.OwnedSerial, IOCTL_SERIAL_SET_TIMEOUTS, &Timeouts, sizeof(Timeouts), NULL, 0);
    }
    return Status;
}

static HANDLE
StandardHandle(
    _In_opt_ HANDLE Handle)
{
    return (ULONG_PTR)Handle >= (ULONG_PTR)-3 ? NULL : Handle;
}

static DEVICE_TYPE
DeviceType(
    _In_opt_ HANDLE Handle)
{
    FILE_FS_DEVICE_INFORMATION Info;
    IO_STATUS_BLOCK IoStatus;

    if (Handle &&
        NT_SUCCESS(NtQueryVolumeInformationFile(Handle, &IoStatus, &Info, sizeof(Info), FileFsDeviceInformation)))
    {
        return Info.DeviceType;
    }
    return 0;
}

static BOOLEAN
KeyboardAbsent(
    _In_ NTSTATUS Status)
{
    return Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_NO_SUCH_DEVICE ||
           Status == STATUS_DEVICE_NOT_CONNECTED || Status == STATUS_DEVICE_REMOVED ||
           Status == STATUS_DELETE_PENDING || Status == STATUS_DEVICE_NOT_READY;
}

static NTSTATUS
OpenKeyboard(VOID)
{
    NTSTATUS Status;

    /* Kbdclass merges the PS/2 and HID ports into a persistent class device. */
    Status = OpenDevice(
        &Console.OwnedKeyboard, DD_KEYBOARD_DEVICE_NAME_U L"0", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE);
    if (NT_SUCCESS(Status))
        Console.Input = Console.OwnedKeyboard;
    return Status;
}

ULONG NTAPI
NtConGetSerialPort(VOID)
{
    RTL_QUERY_REGISTRY_TABLE Query[2] = {{0}};
    ULONG Port = 0;

    Query[0].QueryRoutine = ReadSettings;
    Query[0].Flags = RTL_QUERY_REGISTRY_REQUIRED | RTL_QUERY_REGISTRY_NOEXPAND;
    Query[0].Name = L"SystemStartOptions";
    RtlQueryRegistryValues(RTL_REGISTRY_CONTROL, L"", Query, &Port, NULL);

    return Port;
}

NTSTATUS NTAPI
NtConOpen(VOID)
{
    PRTL_USER_PROCESS_PARAMETERS Params = NtCurrentPeb()->ProcessParameters;
    ULONG Port, Enable = TRUE;
    NTSTATUS Status;

    if (Console.Output)
        return STATUS_SUCCESS;

    Console.StartOfInput = TRUE;
    Console.Input = StandardHandle(Params->StandardInput);
    Console.Output = StandardHandle(Params->StandardOutput);
    Console.InputType = DeviceType(Console.Input);
    Console.OutputType = DeviceType(Console.Output);

    if (Console.Input && Console.Output && Console.InputType != FILE_DEVICE_KEYBOARD)
        return STATUS_SUCCESS;

    Port = NtConGetSerialPort();
    if (!Port && !Console.Output)
    {
        Status = OpenDevice(
            &Console.OwnedScreen, L"\\??\\BlueScreen", GENERIC_READ | GENERIC_WRITE,
            FILE_SHARE_READ | FILE_SHARE_WRITE);
        if (NT_SUCCESS(Status))
            Status = ControlDevice(Console.OwnedScreen, IOCTL_CONSOLE_RESET_SCREEN, &Enable, sizeof(Enable), NULL, 0);
        if (NT_SUCCESS(Status))
        {
            Console.Output = Console.OwnedScreen;
            Console.OutputType = FILE_DEVICE_SCREEN;
            NtConClear();
        }
#ifdef _M_ARM64
        else if (
            Status == STATUS_DEVICE_DOES_NOT_EXIST || Status == STATUS_NO_SUCH_DEVICE ||
            Status == STATUS_OBJECT_NAME_NOT_FOUND)
        {
            if (Console.OwnedScreen)
            {
                NtClose(Console.OwnedScreen);
                Console.OwnedScreen = NULL;
            }
            Port = DEFAULT_DEBUG_PORT;
        }
#endif
        else
            goto Failure;
    }

    if (Port && (!Console.Input || !Console.Output))
    {
        HANDLE Serial;

        if (Console.InputType == FILE_DEVICE_SERIAL_PORT)
            Serial = Console.Input;
        else if (Console.OutputType == FILE_DEVICE_SERIAL_PORT)
            Serial = Console.Output;
        else
        {
            Status = OpenSerial(Port);
#ifdef _M_ARM64
            if (Port == DEFAULT_DEBUG_PORT && (Status == STATUS_OBJECT_NAME_NOT_FOUND || Status == STATUS_DEVICE_BUSY))
                Status = STATUS_DEVICE_NOT_CONNECTED;
#endif
            if (!NT_SUCCESS(Status))
                goto Failure;
            Serial = Console.OwnedSerial;
        }
        if (!Console.Input)
        {
            Console.Input = Serial;
            Console.InputType = FILE_DEVICE_SERIAL_PORT;
        }
        if (!Console.Output)
        {
            Console.Output = Serial;
            Console.OutputType = FILE_DEVICE_SERIAL_PORT;
        }
    }

    if (!Console.Input)
    {
        Console.InputType = FILE_DEVICE_KEYBOARD;
        Status = OpenKeyboard();
        if (!NT_SUCCESS(Status) && !KeyboardAbsent(Status))
            goto Failure;
    }
    return STATUS_SUCCESS;

Failure:
    NtConClose();
    return Status;
}

VOID NTAPI
NtConGetHandles(
    _Out_ PHANDLE Input,
    _Out_ PHANDLE Output)
{
    *Input = Console.Input;
    *Output = Console.Output;
}

VOID NTAPI
NtConClose(VOID)
{
    if (Console.HighSurrogate)
    {
        Console.HighSurrogate = 0;
        NtConWrite(L"\xFFFD", 1);
    }
    NtConFreeLayouts(&Console.Keys);
    if (Console.OwnedKeyboard)
        NtClose(Console.OwnedKeyboard);
    if (Console.OwnedScreen)
        NtClose(Console.OwnedScreen);
    if (Console.OwnedSerial)
        NtClose(Console.OwnedSerial);
    RtlZeroMemory(&Console, sizeof(Console));
}

VOID NTAPI
NtConClear(VOID)
{
    CONSOLE_SCREEN_BUFFER_INFO Info;
    OUTPUT_CHARACTER Fill = {0};
    OUTPUT_ATTRIBUTE Attribute = {0};
    NTSTATUS Status;

    if (Console.OutputType == FILE_DEVICE_SCREEN)
    {
        Status = ControlDevice(Console.Output, IOCTL_CONSOLE_GET_SCREEN_BUFFER_INFO, NULL, 0, &Info, sizeof(Info));
        if (!NT_SUCCESS(Status))
            return;
        Fill.cCharacter = ' ';
        Fill.nLength = Info.dwSize.X * Info.dwSize.Y;
        Attribute.wAttribute = Info.wAttributes;
        Attribute.nLength = Fill.nLength;
        ControlDevice(
            Console.Output, IOCTL_CONSOLE_FILL_OUTPUT_ATTRIBUTE, &Attribute, sizeof(Attribute), &Attribute,
            sizeof(Attribute));
        ControlDevice(Console.Output, IOCTL_CONSOLE_FILL_OUTPUT_CHARACTER, &Fill, sizeof(Fill), &Fill, sizeof(Fill));
        Info.dwCursorPosition.X = Info.dwCursorPosition.Y = 0;
        ControlDevice(Console.Output, IOCTL_CONSOLE_SET_SCREEN_BUFFER_INFO, &Info, sizeof(Info), NULL, 0);
    }
    else if (Console.OutputType == FILE_DEVICE_SERIAL_PORT)
    {
        NtConWrite(L"\x1b[2J\x1b[H", 7);
    }
}

#define OUTPUT_CHARS 256

static NTSTATUS
WriteBlock(
    _In_reads_(Length) PCWSTR Text,
    _In_ ULONG Length)
{
    CHAR Bytes[OUTPUT_CHARS * 3];
    ULONG Count, Done = 0;
    NTSTATUS Status;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset = {0};

    if (Console.OutputType == FILE_DEVICE_SCREEN && !Console.LegacyScreen)
    {
        Status =
            ControlDevice(Console.Output, IOCTL_CONSOLE_WRITE_UNICODE, (PVOID)Text, Length * sizeof(WCHAR), NULL, 0);
        if (Status != STATUS_NOT_SUPPORTED && Status != STATUS_NOT_IMPLEMENTED &&
            Status != STATUS_INVALID_DEVICE_REQUEST)
        {
            return Status;
        }
        Console.LegacyScreen = TRUE;
    }

    if (Console.OutputType == FILE_DEVICE_SCREEN)
        Status = RtlUnicodeToOemN(Bytes, sizeof(Bytes), &Count, Text, Length * sizeof(WCHAR));
    else
        Status = RtlUnicodeToUTF8N(Bytes, sizeof(Bytes), &Count, Text, Length * sizeof(WCHAR));
    if (!NT_SUCCESS(Status))
        return Status;

    while (Done < Count)
    {
        Status = NtWriteFile(
            Console.Output, NULL, NULL, NULL, &IoStatus, Bytes + Done, Count - Done,
            Console.OutputType == FILE_DEVICE_SERIAL_PORT ? &Offset : NULL, NULL);
        Status = FinishIo(Console.Output, Status, &IoStatus);
        /* The VGA screen consumes the entire buffer without reporting a count. */
        if (!NT_SUCCESS(Status) || Console.OutputType == FILE_DEVICE_SCREEN)
            return Status;
        if (!IoStatus.Information)
            return STATUS_IO_DEVICE_ERROR;
        Done += (ULONG)IoStatus.Information;
    }
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
NtConWrite(
    _In_reads_(Length) PCWSTR Text,
    _In_ ULONG Length)
{
    WCHAR Buffer[OUTPUT_CHARS];
    ULONG Count;
    NTSTATUS Status;
    BOOLEAN LastWasCr = Console.LastWasCr;

    if (!Console.Output)
        return STATUS_INVALID_HANDLE;
    while (Length)
    {
        Count = 0;
        if (Console.HighSurrogate)
        {
            Buffer[Count++] = IS_LOW_SURROGATE(*Text) ? Console.HighSurrogate : 0xFFFD;
            Console.HighSurrogate = 0;
        }
        while (Length && Count < RTL_NUMBER_OF(Buffer) - 1)
        {
            if (*Text == L'\n' && !LastWasCr)
                Buffer[Count++] = L'\r';
            LastWasCr = (*Text == L'\r');
            if (Length == 1 && IS_HIGH_SURROGATE(*Text))
            {
                Console.HighSurrogate = *Text;
                --Length;
                break;
            }
            if (Length > 1 && IS_SURROGATE_PAIR(Text[0], Text[1]))
            {
                Buffer[Count++] = *Text++;
                --Length;
            }
            Buffer[Count++] = *Text++;
            --Length;
        }
        if (Count)
        {
            Status = WriteBlock(Buffer, Count);
            if (!NT_SUCCESS(Status))
                return Status;
        }
        Console.LastWasCr = LastWasCr;
    }
    return STATUS_SUCCESS;
}

BOOLEAN NTAPI
NtConTranslateInput(
    _In_opt_ PKEYBOARD_INPUT_DATA Input,
    _Out_ PWCHAR Key)
{
    if (!Input)
    {
        if (!Console.Keys.Remaining)
            return FALSE;
        *Key = *Console.Keys.Pending++;
        --Console.Keys.Remaining;
        return TRUE;
    }

    if (!Console.Keys.Layout && !NT_SUCCESS(NtConLoadLayout(&Console.Keys)))
        return FALSE;
    return NtConTranslateKey(&Console.Keys, Input, Key);
}

static NTSTATUS
ReadKeyboard(
    _Out_ PWCHAR Key)
{
    LARGE_INTEGER Offset = {0}, Retry;
    KEYBOARD_INPUT_DATA Input;
    IO_STATUS_BLOCK IoStatus;
    NTSTATUS Status;

    if (NtConTranslateInput(NULL, Key))
        return STATUS_SUCCESS;

    if (!Console.Keys.Layout)
    {
        Status = NtConLoadLayout(&Console.Keys);
        if (!NT_SUCCESS(Status))
            return Status;
    }

    Retry.QuadPart = -250 * 10000;
    for (;;)
    {
        if (!Console.Input)
        {
            Status = OpenKeyboard();
            if (KeyboardAbsent(Status))
            {
                NtDelayExecution(FALSE, &Retry);
                continue;
            }
            if (!NT_SUCCESS(Status))
                return Status;
        }
        Status = NtReadFile(Console.Input, NULL, NULL, NULL, &IoStatus, &Input, sizeof(Input), &Offset, NULL);
        Status = FinishIo(Console.Input, Status, &IoStatus);
        if (KeyboardAbsent(Status))
        {
            if (Console.OwnedKeyboard)
                NtClose(Console.OwnedKeyboard);
            Console.Input = Console.OwnedKeyboard = NULL;
            Console.Keys.Pressed = 0;
            Console.Keys.SwitchPending = FALSE;
            Console.Keys.DeadKey = 0;
            NtDelayExecution(FALSE, &Retry);
            continue;
        }
        if (!NT_SUCCESS(Status))
            return Status;
        if (IoStatus.Information != sizeof(Input))
            return STATUS_DEVICE_DATA_ERROR;
        if (NtConTranslateKey(&Console.Keys, &Input, Key))
            return STATUS_SUCCESS;
    }
}

static NTSTATUS
ReadByte(
    _Out_ PUCHAR Byte,
    _In_ BOOLEAN Timed)
{
    BOOLEAN Serial = Console.InputType == FILE_DEVICE_SERIAL_PORT;
    IO_STATUS_BLOCK IoStatus;
    LARGE_INTEGER Offset = {0};
    NTSTATUS Status;

    if (Console.HasByte)
    {
        Console.HasByte = FALSE;
        *Byte = Console.Byte;
        return STATUS_SUCCESS;
    }

    for (;;)
    {
        Status = NtReadFile(Console.Input, NULL, NULL, NULL, &IoStatus, Byte, 1, Serial ? &Offset : NULL, NULL);
        Status = FinishIo(Console.Input, Status, &IoStatus);
        if (!NT_SUCCESS(Status))
            return Status;
        if (Status != STATUS_TIMEOUT && IoStatus.Information)
            return STATUS_SUCCESS;
        if (!Serial)
            return STATUS_END_OF_FILE;
        if (Timed)
            return STATUS_TIMEOUT;
    }
}

static NTSTATUS
ReadEscape(
    _Out_ PWCHAR Key)
{
    UCHAR Byte;
    ULONG Parameter = 0;
    BOOLEAN First = TRUE;
    NTSTATUS Status;

    *Key = 0x1B;
    Status = ReadByte(&Byte, TRUE);
    if (Status == STATUS_TIMEOUT)
        return STATUS_SUCCESS;
    if (!NT_SUCCESS(Status))
        return Status;
    if (Byte != '[' && Byte != 'O')
    {
        Console.Byte = Byte;
        Console.HasByte = TRUE;
        return STATUS_SUCCESS;
    }

    for (;;)
    {
        Status = ReadByte(&Byte, TRUE);
        if (Status == STATUS_TIMEOUT)
            return STATUS_SUCCESS;
        if (!NT_SUCCESS(Status))
            return Status;
        if (Byte >= '0' && Byte <= '9')
        {
            if (First)
                Parameter = Parameter * 10 + Byte - '0';
        }
        else if (Byte == ';')
            First = FALSE;
        else
            break;
    }

    switch (Byte)
    {
        case 'A':
            *Key = NTCON_KEY_UP;
            break;
        case 'B':
            *Key = NTCON_KEY_DOWN;
            break;
        case 'C':
            *Key = NTCON_KEY_RIGHT;
            break;
        case 'D':
            *Key = NTCON_KEY_LEFT;
            break;
        case 'H':
            *Key = NTCON_KEY_HOME;
            break;
        case 'F':
            *Key = NTCON_KEY_END;
            break;
        case '~':
            switch (Parameter)
            {
                case 1:
                case 7:
                    *Key = NTCON_KEY_HOME;
                    break;
                case 4:
                case 8:
                    *Key = NTCON_KEY_END;
                    break;
                case 3:
                    *Key = NTCON_KEY_DELETE;
                    break;
            }
            break;
    }
    return STATUS_SUCCESS;
}

static NTSTATUS
ReadCharacter(
    _Out_ PWCHAR Key)
{
    UCHAR Byte;
    ULONG Code, Remaining, Minimum;
    NTSTATUS Status;

    Status = ReadByte(&Byte, FALSE);
    if (!NT_SUCCESS(Status))
        return Status;
    if (Byte < 0x80)
    {
        *Key = Byte;
        return STATUS_SUCCESS;
    }

    *Key = 0xFFFD;
    if (Byte < 0xC2 || Byte > 0xF4)
        return STATUS_SUCCESS;
    if (Byte < 0xE0)
    {
        Code = Byte & 0x1F;
        Remaining = 1;
        Minimum = 0x80;
    }
    else if (Byte < 0xF0)
    {
        Code = Byte & 0x0F;
        Remaining = 2;
        Minimum = 0x800;
    }
    else
    {
        Code = Byte & 0x07;
        Remaining = 3;
        Minimum = 0x10000;
    }
    while (Remaining--)
    {
        Status = ReadByte(&Byte, FALSE);
        if (Status == STATUS_END_OF_FILE)
            return STATUS_SUCCESS;
        if (!NT_SUCCESS(Status))
            return Status;
        if ((Byte & 0xC0) != 0x80)
        {
            Console.Byte = Byte;
            Console.HasByte = TRUE;
            return STATUS_SUCCESS;
        }
        Code = (Code << 6) | (Byte & 0x3F);
    }
    if (Code < Minimum || Code > 0x10FFFF || (Code >= 0xD800 && Code <= 0xDFFF))
        return STATUS_SUCCESS;
    if (Code < 0x10000)
        *Key = (WCHAR)Code;
    else
    {
        Code -= 0x10000;
        *Key = (WCHAR)(HIGH_SURROGATE_START + (Code >> 10));
        Console.LowSurrogate = (WCHAR)(LOW_SURROGATE_START + (Code & 0x3FF));
    }
    return STATUS_SUCCESS;
}

NTSTATUS NTAPI
NtConReadKey(
    _Out_ PWCHAR Key)
{
    NTSTATUS Status;

    if (Console.InputType == FILE_DEVICE_KEYBOARD)
        return ReadKeyboard(Key);
    if (!Console.Input)
        return STATUS_INVALID_HANDLE;
    if (Console.LowSurrogate)
    {
        *Key = Console.LowSurrogate;
        Console.LowSurrogate = 0;
        return STATUS_SUCCESS;
    }

    for (;;)
    {
        Status = ReadCharacter(Key);
        if (!NT_SUCCESS(Status))
            return Status;
        if (Console.StartOfInput)
        {
            Console.StartOfInput = FALSE;
            if (*Key == 0xFEFF)
                continue;
        }
        if (!Console.SkipLf || *Key != L'\n')
            break;
        Console.SkipLf = FALSE;
    }
    Console.SkipLf = (*Key == L'\r');
    if (*Key == L'\n')
        *Key = L'\r';
    if (Console.InputType == FILE_DEVICE_SERIAL_PORT)
    {
        if (*Key == 0x1B)
            return ReadEscape(Key);
        if (*Key == 0x7F)
            *Key = L'\b';
    }
    return STATUS_SUCCESS;
}
