/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Spawn file actions, executable search and exec family
 */

#include "psx.h"

typedef struct _PSX_ACTION
{
    struct _PSX_ACTION *Next;
    int Number, Source, Flags;
    mode_t Mode;
    char *Path;
} PSX_ACTION;

int
posix_spawn_file_actions_init(posix_spawn_file_actions_t *Actions)
{
    *Actions = NULL;
    return 0;
}

int
posix_spawn_file_actions_destroy(posix_spawn_file_actions_t *Actions)
{
    while (*Actions)
    {
        PSX_ACTION *Action = *Actions;
        *Actions = Action->Next;
        free(Action->Path);
        free(Action);
    }
    return 0;
}

static int
AddAction(PSX_ACTION **Actions, int Number, int Source, const char *Path, int Flags, mode_t Mode)
{
    PSX_ACTION *Action;
    if (Number < 0)
        return EBADF;
    Action = calloc(1, sizeof(*Action));
    if (!Action)
        return ENOMEM;
    if (Path)
    {
        Action->Path = strdup(Path);
        if (!Action->Path)
        {
            free(Action);
            return ENOMEM;
        }
    }
    Action->Number = Number;
    Action->Source = Source;
    Action->Flags = Flags;
    Action->Mode = Mode;
    while (*Actions)
        Actions = &(*Actions)->Next;
    *Actions = Action;
    return 0;
}

int
posix_spawn_file_actions_addclose(posix_spawn_file_actions_t *Actions, int Number)
{
    return AddAction(Actions, Number, -1, NULL, 0, 0);
}

int
posix_spawn_file_actions_adddup2(posix_spawn_file_actions_t *Actions, int Old, int New)
{
    return Old < 0 ? EBADF : AddAction(Actions, New, Old, NULL, 0, 0);
}

int
posix_spawn_file_actions_addopen(
    posix_spawn_file_actions_t *Actions,
    int Number,
    const char *Path,
    int Flags,
    mode_t Mode)
{
    return AddAction(Actions, Number, -1, Path, Flags, Mode);
}

static int
ApplyActions(PSX_FD *Files, int Capacity, PSX_ACTION *Action)
{
    int i, Number;
    HANDLE Copy;
    NTSTATUS Status;

    for (i = 0; i < Capacity; ++i)
    {
        if (!Files[i].Handle)
            continue;
        Status = NtDuplicateObject(
            NtCurrentProcess(), Files[i].Handle, NtCurrentProcess(), &Copy, 0, 0, DUPLICATE_SAME_ACCESS);
        if (!NT_SUCCESS(Status))
            return PsxError(Status);
        if (PsxInstall(i, Copy, Files[i].Flags) < 0)
        {
            NtClose(Copy);
            return -1;
        }
        PsxRestoreDescription(i, Files[i].Description);
    }
    for (; Action; Action = Action->Next)
    {
        Number = Action->Number;
        if (Action->Source >= 0)
        {
            if (dup2(Action->Source, Number) < 0 || fcntl(Number, F_SETFD, 0) < 0)
                return -1;
        }
        else
        {
            if (Number < PsxCapacity && PsxFiles[Number].Handle)
                close(Number);
            if (!Action->Path)
                continue;
            i = open(Action->Path, Action->Flags, Action->Mode);
            if (i < 0)
                return -1;
            if (i != Number)
            {
                if (dup2(i, Number) < 0)
                    return -1;
                close(i);
            }
        }
    }
    return 0;
}

static int
Search(pid_t *Id, const char *File, char *const Args[], char *const Env[], BOOLEAN Replace)
{
    const char *Directory, *End;
    char *Path;
    size_t Length;
    int Error = ENOENT;

    if (!*File)
        return PsxFail(ENOENT);
    if (strchr(File, '/'))
        return PsxStart(Id, File, Args, Env, Replace);
    Directory = getenv("PATH");
    if (!Directory)
        Directory = "/bin:/usr/bin";
    for (;;)
    {
        End = strchr(Directory, ':');
        Length = End ? (size_t)(End - Directory) : strlen(Directory);
        Path = malloc(Length + strlen(File) + 2);
        if (!Path)
            return -1;
        memcpy(Path, Directory, Length);
        if (Length)
            Path[Length++] = '/';
        strcpy(Path + Length, File);
        if (PsxStart(Id, Path, Args, Env, Replace) == 0)
        {
            free(Path);
            return 0;
        }
        free(Path);
        if (errno == EACCES)
            Error = EACCES;
        else if (errno != ENOENT && errno != ENOTDIR)
            return -1;
        if (!End)
            return PsxFail(Error);
        Directory = End + 1;
    }
}

static int
Spawn(
    pid_t *Id,
    const char *Path,
    const posix_spawn_file_actions_t *Actions,
    const posix_spawnattr_t *Attributes,
    char *const Args[],
    char *const Env[],
    BOOLEAN UsePath)
{
    PSX_FD *Files;
    int Capacity, i, Result = -1, Error;
    if (Attributes)
        return ENOTSUP;
    PsxEnter();
    Files = PsxFiles;
    Capacity = PsxCapacity;
    if (Actions && *Actions)
    {
        PsxFiles = NULL;
        PsxCapacity = 0;
        if (ApplyActions(Files, Capacity, *Actions) < 0)
            goto Done;
    }
    Result = UsePath ? Search(Id, Path, Args, Env, FALSE) : PsxStart(Id, Path, Args, Env, FALSE);
Done:
    Error = Result < 0 ? errno : 0;
    if (Actions && *Actions)
    {
        for (i = 0; i < PsxCapacity; ++i)
            if (PsxFiles[i].Handle)
                close(i);
        free(PsxFiles);
        PsxFiles = Files;
        PsxCapacity = Capacity;
    }
    PsxLeave();
    return Error;
}

int
posix_spawn(
    pid_t *Id,
    const char *Path,
    const posix_spawn_file_actions_t *Actions,
    const posix_spawnattr_t *Attributes,
    char *const Args[],
    char *const Env[])
{
    return Spawn(Id, Path, Actions, Attributes, Args, Env, FALSE);
}

int
posix_spawnp(
    pid_t *Id,
    const char *File,
    const posix_spawn_file_actions_t *Actions,
    const posix_spawnattr_t *Attributes,
    char *const Args[],
    char *const Env[])
{
    return Spawn(Id, File, Actions, Attributes, Args, Env, TRUE);
}

int
execve(const char *Path, char *const Args[], char *const Env[])
{
    return PsxStart(NULL, Path, Args, Env, TRUE);
}

int
execv(const char *Path, char *const Args[])
{
    return execve(Path, Args, environ);
}

int
execvp(const char *File, char *const Args[])
{
    return Search(NULL, File, Args, environ, TRUE);
}

static int
ExecuteList(const char *File, const char *First, va_list List, BOOLEAN UsePath, BOOLEAN HasEnv)
{
    va_list Copy;
    char **Args, **Env;
    size_t Count = 1, i;

    va_copy(Copy, List);
    while (va_arg(Copy, char *))
        ++Count;
    va_end(Copy);
    Args = malloc((Count + 1) * sizeof(*Args));
    if (!Args)
        return -1;
    Args[0] = (char *)First;
    for (i = 1; i <= Count; ++i)
        Args[i] = va_arg(List, char *);
    Env = HasEnv ? va_arg(List, char **) : environ;
    if (UsePath)
        execvp(File, Args);
    else
        execve(File, Args, Env);
    free(Args);
    return -1;
}

int
execl(const char *Path, const char *First, ...)
{
    va_list List;
    va_start(List, First);
    ExecuteList(Path, First, List, FALSE, FALSE);
    va_end(List);
    return -1;
}

int
execle(const char *Path, const char *First, ...)
{
    va_list List;
    va_start(List, First);
    ExecuteList(Path, First, List, FALSE, TRUE);
    va_end(List);
    return -1;
}

int
execlp(const char *File, const char *First, ...)
{
    va_list List;
    va_start(List, First);
    ExecuteList(File, First, List, TRUE, FALSE);
    va_end(List);
    return -1;
}
