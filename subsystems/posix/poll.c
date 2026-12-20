/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Descriptor readiness and timed waits
 */

#include "psx.h"
#include "include/sys/select.h"

#define FILE_PIPE_CONNECTED_STATE 3

short
PsxEvents(PSX_FD *File)
{
    BOOLEAN Read = (File->Flags & O_ACCMODE) != O_WRONLY;
    BOOLEAN Write = (File->Flags & O_ACCMODE) != O_RDONLY;
    short Events = 0;

    if (File->Device == FILE_DEVICE_NAMED_PIPE)
    {
        FILE_PIPE_LOCAL_INFORMATION Info;
        IO_STATUS_BLOCK Io;
        NTSTATUS Status;

        Status = NtQueryInformationFile(File->Handle, &Io, &Info, sizeof(Info), FilePipeLocalInformation);
        if (!NT_SUCCESS(Status))
            return Write ? POLLERR : POLLHUP;
        if (Read && Info.ReadDataAvailable)
            Events |= POLLIN;
        if (Info.NamedPipeState != FILE_PIPE_CONNECTED_STATE)
            Events |= Write ? POLLERR : POLLHUP;
        else if (Write && Info.WriteQuotaAvailable)
            Events |= POLLOUT;
        return Events;
    }
    if (Read && PsxIsTerminal(File))
    {
        int Ready = PsxTerminalReady(File);
        if (Ready < 0)
            return POLLERR;
        Read = Ready != 0;
    }
    return (Read ? POLLIN : 0) | (Write ? POLLOUT : 0);
}

static int
Poll(struct pollfd *Fds, nfds_t Count, LONGLONG Timeout)
{
    LONGLONG Start = PsxTicks(), Remaining;
    nfds_t i;
    int Ready;

    if (PsxDispatch())
        return PsxFail(EINTR);
    for (;;)
    {
        Ready = 0;
        for (i = 0; i < Count; ++i)
        {
            struct pollfd *Entry = &Fds[i];
            PSX_FD File;
            Entry->revents = 0;
            if (Entry->fd < 0)
                continue;
            if (PsxReference(Entry->fd, &File) < 0)
                Entry->revents = POLLNVAL;
            else
            {
                Entry->revents = PsxEvents(&File) & (Entry->events | POLLERR | POLLHUP);
                NtClose(File.Handle);
            }
            if (Entry->revents)
                ++Ready;
        }
        Remaining = Timeout < 0 ? 100000 : Timeout - (PsxTicks() - Start);
        if (Ready || Remaining <= 0)
            return Ready;
        if (PsxPause(Remaining))
            return PsxFail(EINTR);
    }
}

int
poll(struct pollfd *Fds, nfds_t Count, int Timeout)
{
    return Poll(Fds, Count, Timeout * 10000LL);
}

int
select(int Count, fd_set *Read, fd_set *Write, fd_set *Except, struct timeval *Timeout)
{
    struct pollfd *Fds;
    int i, Number, Result, Used = 0;
    LONGLONG Ticks = -1;

    if (Count < 0 || Count > FD_SETSIZE)
        return PsxFail(EINVAL);
    if (Timeout)
    {
        if (Timeout->tv_sec < 0 || Timeout->tv_usec < 0 || Timeout->tv_usec >= 1000000)
            return PsxFail(EINVAL);
        Ticks = Timeout->tv_sec >= MAXLONGLONG / 10000000 ? MAXLONGLONG
                                                          : Timeout->tv_sec * 10000000LL + Timeout->tv_usec * 10;
    }
    Fds = Count ? calloc(Count, sizeof(*Fds)) : NULL;
    if (Count && !Fds)
        return -1;
    for (Number = 0; Number < Count; ++Number)
    {
        short Events = 0;
        if (Read && FD_ISSET(Number, Read))
            Events |= POLLIN;
        if (Write && FD_ISSET(Number, Write))
            Events |= POLLOUT;
        if (Except && FD_ISSET(Number, Except))
            Events |= POLLPRI;
        if (Events)
        {
            Fds[Used].fd = Number;
            Fds[Used++].events = Events;
        }
    }
    Result = Poll(Fds, Used, Ticks);
    if (Result < 0)
        goto Done;
    for (i = 0; i < Used; ++i)
    {
        if (Fds[i].revents & POLLNVAL)
        {
            Result = PsxFail(EBADF);
            goto Done;
        }
    }
    if (Read)
        FD_ZERO(Read);
    if (Write)
        FD_ZERO(Write);
    if (Except)
        FD_ZERO(Except);
    Result = 0;
    for (i = 0; i < Used; ++i)
    {
        short Events = Fds[i].revents;
        Number = Fds[i].fd;
        if ((Fds[i].events & POLLIN) && (Events & (POLLIN | POLLHUP | POLLERR)))
        {
            FD_SET(Number, Read);
            ++Result;
        }
        if ((Fds[i].events & POLLOUT) && (Events & (POLLOUT | POLLERR)))
        {
            FD_SET(Number, Write);
            ++Result;
        }
        if (Events & POLLPRI)
        {
            FD_SET(Number, Except);
            ++Result;
        }
    }
Done:
    free(Fds);
    return Result;
}
