/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Client startup, environment, memory and diagnostics
 */

#include "psx.h"

int
main(int, char **, char **);
char **environ;
UNICODE_STRING PsxRoot;

int *
__psx_errno(void)
{
    return (int *)&NtCurrentTeb()->UserReserved[0];
}

int
PsxError(NTSTATUS Status)
{
    switch (Status)
    {
        case STATUS_NO_SUCH_FILE:
        case STATUS_OBJECT_NAME_NOT_FOUND:
        case STATUS_OBJECT_PATH_NOT_FOUND:
        case STATUS_DELETE_PENDING:
            return PsxFail(ENOENT);
        case STATUS_REPARSE_POINT_NOT_RESOLVED:
            return PsxFail(ELOOP);
        case STATUS_INVALID_HANDLE:
            return PsxFail(EBADF);
        case STATUS_NO_MEMORY:
        case STATUS_INSUFFICIENT_RESOURCES:
            return PsxFail(ENOMEM);
        case STATUS_OBJECT_NAME_COLLISION:
            return PsxFail(EEXIST);
        case STATUS_FILE_IS_A_DIRECTORY:
            return PsxFail(EISDIR);
        case STATUS_NOT_A_DIRECTORY:
            return PsxFail(ENOTDIR);
        case STATUS_DIRECTORY_NOT_EMPTY:
            return PsxFail(ENOTEMPTY);
        case STATUS_INVALID_IMAGE_FORMAT:
        case STATUS_INVALID_IMAGE_NOT_MZ:
            return PsxFail(ENOEXEC);
        case STATUS_CANNOT_DELETE:
        case STATUS_SHARING_VIOLATION:
        case STATUS_ACCESS_DENIED:
            return PsxFail(EACCES);
        case STATUS_MEDIA_WRITE_PROTECTED:
            return PsxFail(EROFS);
        case STATUS_DISK_FULL:
            return PsxFail(ENOSPC);
        case STATUS_NAME_TOO_LONG:
            return PsxFail(ENAMETOOLONG);
        case STATUS_NOT_SAME_DEVICE:
            return PsxFail(EXDEV);
        case STATUS_TOO_MANY_OPENED_FILES:
            return PsxFail(EMFILE);
        case STATUS_PIPE_BROKEN:
        case STATUS_PIPE_CLOSING:
        case STATUS_PIPE_DISCONNECTED:
            return PsxFail(EPIPE);
        case STATUS_PIPE_EMPTY:
            return PsxFail(EAGAIN);
        case STATUS_PIPE_BUSY:
            return PsxFail(EBUSY);
        case STATUS_PRIVILEGE_NOT_HELD:
            return PsxFail(EPERM);
        case STATUS_INVALID_DEVICE_REQUEST:
            return PsxFail(ESPIPE);
        case STATUS_INVALID_PARAMETER:
        case STATUS_OBJECT_NAME_INVALID:
        case STATUS_OBJECT_PATH_SYNTAX_BAD:
            return PsxFail(EINVAL);
        case STATUS_NOT_SUPPORTED:
            return PsxFail(ENOTSUP);
        default:
            return PsxFail(EIO);
    }
}

char *
strerror(int Error)
{
    switch (Error)
    {
        case 0:
            return "Success";
        case ENOENT:
            return "No such file or directory";
        case EBADF:
            return "Bad file descriptor";
        case ENOMEM:
            return "Out of memory";
        case EEXIST:
            return "File exists";
        case EISDIR:
            return "Is a directory";
        case ENOTDIR:
            return "Not a directory";
        case ENOTEMPTY:
            return "Directory not empty";
        case ENOEXEC:
            return "Invalid executable";
        case EACCES:
            return "Permission denied";
        case EROFS:
            return "Read-only file system";
        case ENOSPC:
            return "No space left on device";
        case ENAMETOOLONG:
            return "File name too long";
        case EXDEV:
            return "Cross-device link";
        case EMFILE:
            return "Too many open files";
        case EPIPE:
            return "Broken pipe";
        case ESPIPE:
            return "Illegal seek";
        case EINVAL:
            return "Invalid argument";
        case ENOTSUP:
            return "Operation not supported";
        case ECHILD:
            return "No child processes";
        case E2BIG:
            return "Argument list too long";
        case ERANGE:
            return "Result out of range";
        case EILSEQ:
            return "Invalid character sequence";
        case EAGAIN:
            return "Resource temporarily unavailable";
        case EINTR:
            return "Interrupted system call";
        case ESRCH:
            return "No such process";
        case ETIMEDOUT:
            return "Timed out";
        case EDEADLK:
            return "Resource deadlock avoided";
        case ENOTTY:
            return "Inappropriate ioctl for device";
        case EIO:
            return "Input/output error";
        default:
            return "Unknown error";
    }
}

void *
malloc(size_t Size)
{
    void *Block = RtlAllocateHeap(RtlGetProcessHeap(), 0, Size);
    if (!Block)
        errno = ENOMEM;
    return Block;
}

void
free(void *Block)
{
    if (Block)
        RtlFreeHeap(RtlGetProcessHeap(), 0, Block);
}

void *
realloc(void *Block, size_t Size)
{
    if (!Block)
        return malloc(Size);
    if (!Size)
    {
        free(Block);
        return NULL;
    }
    Block = RtlReAllocateHeap(RtlGetProcessHeap(), 0, Block, Size);
    if (!Block)
        errno = ENOMEM;
    return Block;
}

void *
calloc(size_t Count, size_t Size)
{
    void *Block;
    if (Count && Size > (size_t)-1 / Count)
    {
        errno = ENOMEM;
        return NULL;
    }
    Block = malloc(Count * Size);
    if (Block)
        memset(Block, 0, Count * Size);
    return Block;
}

char *
strdup(const char *Text)
{
    char *Copy = malloc(strlen(Text) + 1);
    return Copy ? strcpy(Copy, Text) : NULL;
}

char *
PsxUtf8(PCWSTR Text, ULONG Size)
{
    ULONG Bytes;
    char *Result = malloc((Size / sizeof(WCHAR)) * 3 + 1);
    if (!Result)
        return NULL;
    if (RtlUnicodeToUTF8N(Result, (Size / sizeof(WCHAR)) * 3, &Bytes, Text, Size) != STATUS_SUCCESS)
    {
        free(Result);
        errno = EILSEQ;
        return NULL;
    }
    Result[Bytes] = 0;
    return Result;
}

PWSTR
PsxWide(const char *Text)
{
    size_t Length = strlen(Text);
    ULONG Bytes;
    PWSTR Result;
    if (Length > MAXULONG / sizeof(WCHAR) - 1)
    {
        errno = E2BIG;
        return NULL;
    }
    Result = malloc((Length + 1) * sizeof(WCHAR));
    if (!Result)
        return NULL;
    if (RtlUTF8ToUnicodeN(Result, Length * sizeof(WCHAR), &Bytes, Text, Length) != STATUS_SUCCESS)
    {
        free(Result);
        errno = EILSEQ;
        return NULL;
    }
    Result[Bytes / sizeof(WCHAR)] = 0;
    return Result;
}

static size_t
FindVariable(const char *Name, size_t Length)
{
    size_t i;
    for (i = 0; environ[i]; ++i)
    {
        if (!strncmp(environ[i], Name, Length) && environ[i][Length] == '=')
            break;
    }
    return i;
}

char *
getenv(const char *Name)
{
    size_t Length = strlen(Name);
    char *Entry;
    PsxEnter();
    Entry = environ[FindVariable(Name, Length)];
    PsxLeave();
    return Entry ? Entry + Length + 1 : NULL;
}

/* Returned strings may still be in use by other threads. Intern assignments
 * so replacing or removing an entry never invalidates a getenv result. */
typedef struct _PSX_VARIABLE
{
    struct _PSX_VARIABLE *Next;
    char Text[1];
} PSX_VARIABLE;

static PSX_VARIABLE *Variables;
static size_t Capacity;

static int
SetVariable(const char *Name, const char *Value, int Overwrite)
{
    size_t Length = strlen(Name), i;
    char **New;
    PSX_VARIABLE *Variable;

    if (!Length || strchr(Name, '='))
        return PsxFail(EINVAL);
    i = FindVariable(Name, Length);
    if (environ[i] && !Overwrite)
        return 0;
    for (Variable = Variables; Variable; Variable = Variable->Next)
    {
        if (!strncmp(Variable->Text, Name, Length) && Variable->Text[Length] == '=' &&
            !strcmp(Variable->Text + Length + 1, Value))
            break;
    }
    if (!Variable)
    {
        Variable = malloc(sizeof(*Variable) + Length + strlen(Value) + 1);
        if (!Variable)
            return -1;
        strcpy(Variable->Text, Name);
        Variable->Text[Length] = '=';
        strcpy(Variable->Text + Length + 1, Value);
        Variable->Next = Variables;
        Variables = Variable;
    }
    if (!environ[i])
    {
        /* An earlier vector may still be passed as envp to exec or spawn. */
        if (i + 2 > Capacity)
        {
            New = malloc((i + 2) * 2 * sizeof(*New));
            if (!New)
                return -1;
            memcpy(New, environ, (i + 1) * sizeof(*New));
            Capacity = (i + 2) * 2;
            environ = New;
        }
        environ[i + 1] = NULL;
    }
    environ[i] = Variable->Text;
    return 0;
}

int
setenv(const char *Name, const char *Value, int Overwrite)
{
    int Result;
    PsxEnter();
    Result = SetVariable(Name, Value, Overwrite);
    PsxLeave();
    return Result;
}

int
unsetenv(const char *Name)
{
    size_t Length = strlen(Name), i;
    if (!Length || strchr(Name, '='))
        return PsxFail(EINVAL);
    PsxEnter();
    i = FindVariable(Name, Length);
    if (environ[i])
    {
        do
        {
            environ[i] = environ[i + 1];
        } while (environ[i++]);
    }
    PsxLeave();
    return 0;
}

static int
ReadEnvironment(PCWSTR Block)
{
    PCWSTR p;
    size_t i = 0;
    for (p = Block; p && *p; p += wcslen(p) + 1)
        ++i;
    Capacity = i + 1;
    environ = calloc(Capacity, sizeof(*environ));
    if (!environ)
        return -1;
    for (i = 0, p = Block; p && *p; p += wcslen(p) + 1)
    {
        environ[i] = PsxUtf8(p, wcslen(p) * sizeof(WCHAR));
        if (!environ[i++])
            return -1;
    }
    return 0;
}

static int
ReadArguments(PUNICODE_STRING Line, char ***Result)
{
    char *Source = PsxUtf8(Line->Buffer, Line->Length), *Dest = Source;
    char **Args;
    int Count = 0;
    BOOLEAN Quoted;
    size_t Slashes;

    if (!Source)
        return -1;
    Args = malloc((Line->Length / sizeof(WCHAR) + 2) * sizeof(*Args));
    if (!Args)
        return -1;
    while (*Source)
    {
        while (*Source == ' ' || *Source == '\t')
            ++Source;
        if (!*Source)
            break;
        Args[Count++] = Dest;
        Quoted = FALSE;
        while (*Source && (Quoted || (*Source != ' ' && *Source != '\t')))
        {
            for (Slashes = 0; *Source == '\\'; ++Source)
                ++Slashes;
            if (*Source == '"')
            {
                for (; Slashes >= 2; Slashes -= 2)
                    *Dest++ = '\\';
                if (Slashes)
                    *Dest++ = '"';
                else
                    Quoted = !Quoted;
                ++Source;
            }
            else
            {
                while (Slashes--)
                    *Dest++ = '\\';
                if (*Source && (Quoted || (*Source != ' ' && *Source != '\t')))
                    *Dest++ = *Source++;
            }
        }
        if (*Source)
            ++Source;
        *Dest++ = 0;
    }
    Args[Count] = NULL;
    *Result = Args;
    return Count;
}

typedef void (*EXIT_ROUTINE)(void);
static EXIT_ROUTINE *ExitRoutines;
static size_t ExitCount;

int
atexit(EXIT_ROUTINE Function)
{
    EXIT_ROUTINE *New;
    PsxEnter();
    New = realloc(ExitRoutines, (ExitCount + 1) * sizeof(*New));
    if (!New)
    {
        PsxLeave();
        return -1;
    }
    ExitRoutines = New;
    ExitRoutines[ExitCount++] = Function;
    PsxLeave();
    return 0;
}

void
_exit(int Code)
{
    NtTerminateProcess(NtCurrentProcess(), Code & 255);
    RtlRaiseStatus(STATUS_UNSUCCESSFUL);
}

void
_Exit(int Code)
{
    _exit(Code);
}

void
exit(int Code)
{
    PsxEnter();
    while (ExitCount)
    {
        EXIT_ROUTINE Routine = ExitRoutines[--ExitCount];
        PsxLeave();
        Routine();
        PsxEnter();
    }
    PsxLeave();
    _exit(Code);
}

void
abort(void)
{
    raise(SIGABRT);
    NtTerminateProcess(NtCurrentProcess(), PSX_SIGNAL_STATUS(SIGABRT));
    RtlRaiseStatus(STATUS_FATAL_APP_EXIT);
}

VOID NTAPI
NtProcessStartup(PPEB Peb)
{
    PRTL_USER_PROCESS_PARAMETERS Params = RtlNormalizeProcessParams(Peb->ProcessParameters);
    NTSTATUS Status;
    char **Args;
    int Count;

    if (PsxInitializeThreads() < 0)
        _exit(127);
    Status = RtlQueryUnixRoot(NULL, &PsxRoot);
    if (!NT_SUCCESS(Status))
    {
        NtTerminateProcess(NtCurrentProcess(), Status);
        return;
    }
    Count = ReadArguments(&Params->CommandLine, &Args);
    if (Count < 0 || ReadEnvironment(Params->Environment) < 0 || PsxInitializeProcess(Params) < 0)
    {
        _exit(127);
        return;
    }
    /* A native shell supplies a DOS program name. Preserve argv[0] on exec. */
    if (!Params->RuntimeData.Length && Count)
    {
        char *Name = Args[0], *p;
        if (Name[0] && Name[1] == ':' && (Name[2] == '\\' || Name[2] == '/'))
        {
            Args[0] = malloc(strlen(Name) + 5);
            if (!Args[0])
                _exit(127);
            strcpy(Args[0], "/mnt/c");
            Args[0][5] = Name[0] | 32;
            strcpy(Args[0] + 6, Name + 2);
        }
        for (p = Args[0]; *p; ++p)
            if (*p == '\\')
                *p = '/';
    }
    exit(main(Count, Args, environ));
}
