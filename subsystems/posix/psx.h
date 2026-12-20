/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Native client runtime
 */

#pragma once

#define _NTSYSTEM_
#include <stdarg.h>
#define WIN32_NO_STATUS
#include <windef.h>
#include <winbase.h>
#define NTOS_MODE_USER
#include <ndk/exfuncs.h>
#include <ndk/iofuncs.h>
#include <ndk/kefuncs.h>
#include <ndk/lpcfuncs.h>
#include <ndk/mmfuncs.h>
#include <ndk/obfuncs.h>
#include <ndk/psfuncs.h>
#include <ndk/rtlfuncs.h>
#include <ndk/sefuncs.h>
#include <reactos/unix.h>
#include <reactos/subsys/sm/smmsg.h>

#include "include/errno.h"
#include "include/fcntl.h"
#include "include/unistd.h"
#include "include/sys/stat.h"
#include "include/sys/wait.h"
#include "include/spawn.h"
#include "include/dirent.h"
#include "include/stdlib.h"
#include "include/string.h"
#include "include/pthread.h"
#include "include/poll.h"
#include "include/termios.h"

NTSTATUS
NTAPI
RtlUnicodeToUTF8N(
    PCHAR Destination,
    ULONG Capacity,
    PULONG Written,
    PCWSTR Source,
    ULONG Size);

typedef struct _PSX_FD
{
    HANDLE Handle;
    int Flags;
    ULONG Device;
    ULONG Description;
} PSX_FD;

extern PSX_FD *PsxFiles;
extern int PsxCapacity;
extern UNICODE_STRING PsxRoot;
extern pid_t PsxPid, PsxParent;

int
PsxError(NTSTATUS Status);
char *
PsxUtf8(PCWSTR Text, ULONG Size);
PWSTR
PsxWide(
    const char *Text);

int
PsxPath(const char *Path, PUNICODE_STRING Name);
int
PsxInstall(int Number, HANDLE Handle, int Flags);
PSX_FD *
PsxLookup(int Number);
int
PsxInitializeProcess(PRTL_USER_PROCESS_PARAMETERS Parameters);
int
PsxOpen(const char *Path, ACCESS_MASK Access, ULONG Disposition, ULONG Options, PHANDLE File);
int
rename(const char *, const char *);

static inline int
PsxFail(int Error)
{
    errno = Error;
    return -1;
}

int
PsxStart(pid_t *Id, const char *Path, char *const Args[], char *const Env[], BOOLEAN Replace);

struct _PSX_THREAD
{
    pthread_t Next;
    HANDLE Handle;
    void *(*Start)(void *);
    void *Argument, *Result;
    BOOLEAN Detached, Joining, Exited, Restart;
    sigset_t Mask, Pending;
    void *Values[PTHREAD_KEYS_MAX];
};

extern pthread_t PsxThreads;
extern pthread_mutex_t PsxLock;
#define PsxEnter() pthread_mutex_lock(&PsxLock)
#define PsxLeave() pthread_mutex_unlock(&PsxLock)

int PsxInitializeThreads(void);
void PsxAfterFork(pthread_t);
void PsxResetStreams(void);
void PsxResetSignals(void);
void PsxResetTerminal(void);
int PsxDispatch(void);
void PsxPostSignal(int);
int PsxKillChild(pid_t, int);
BOOLEAN PsxCheckChildren(void);
void PsxWatchChildren(void);
LONGLONG PsxTicks(void);
int PsxPause(LONGLONG);
void PsxRestoreDescription(int, ULONG);
int PsxReference(int, PSX_FD *);
short PsxEvents(PSX_FD *);
int PsxTerminalReady(PSX_FD *);
ssize_t PsxTerminalRead(PSX_FD *, char *, ULONG);
ssize_t PsxTerminalWrite(PSX_FD *, const char *, ULONG);
#define PSX_SIGNAL_STATUS(n) ((NTSTATUS)(0xe0500000U | (n)))
extern mode_t PsxMask;
int PsxCreate(const char *, ACCESS_MASK, ULONG, ULONG, mode_t, PHANDLE);

static inline BOOLEAN
PsxIsTerminal(const PSX_FD *File)
{
    return File->Device == FILE_DEVICE_KEYBOARD || File->Device == FILE_DEVICE_SCREEN ||
           File->Device == FILE_DEVICE_SERIAL_PORT;
}
