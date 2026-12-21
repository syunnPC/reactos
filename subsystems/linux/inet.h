/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#define LX_INET 2
#define LX_STREAM 1
#define LX_DGRAM 2
#define LX_PEEK 2
#define LX_TRUNC 32
#define LX_DONTWAIT 64

typedef struct
{
    PVOID Name;
    ULONG NameLength;
    LX_IOVEC *Io;
    SIZE_T Count;
    PUCHAR Control;
    SIZE_T ControlLength;
    ULONG Flags;
} LX_MESSAGE;

/* Index zero is never allocated by the shared AF_UNIX transport. An INET
 * file carries an AFD handle and its state follows LX_STATE in the section. */
LONG LxInetCreate(ULONG Flags, ULONG Protocol);
LONG LxInetOperation(LX_FILE *File, ULONG Op, ULONG_PTR B, ULONG_PTR C, ULONG_PTR D, ULONG_PTR E);
LONG LxInetMessage(LX_FILE *File, LX_MESSAGE *Message, ULONG Flags, BOOLEAN Write, PUCHAR Data, ULONG Size);
LONG LxInetEvents(LX_FILE *File, PULONG Available, PULONG Sequence, LX_WAIT_SET *Set);
LONG LxRouteDump(PVOID Data, ULONG Length, ULONG Port, PUCHAR Output, ULONG Capacity);
