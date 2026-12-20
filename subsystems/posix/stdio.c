/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Unbuffered C streams
 */

#include "include/stdio.h"
#include "include/stdlib.h"
#include "include/string.h"
#include "include/unistd.h"
#include "include/fcntl.h"
#include <limits.h>
#include "include/errno.h"
#include "include/pthread.h"

extern pthread_mutex_t PsxLock;

int
_vsnprintf(char *, size_t, const char *, va_list);

struct _PSX_STREAM
{
    int Number;
    int Error, End;
    pthread_mutex_t Lock;
    FILE *Next;
};

#define STREAM_LOCK {NULL, NULL, 0, PTHREAD_MUTEX_RECURSIVE}
static FILE Standard[] = {{0, 0, 0, STREAM_LOCK, NULL}, {1, 0, 0, STREAM_LOCK, NULL}, {2, 0, 0, STREAM_LOCK, NULL}};
static FILE *Streams;
FILE *stdin = Standard, *stdout = Standard + 1, *stderr = Standard + 2;

void
PsxResetStreams(void)
{
    FILE *Stream;
    pthread_mutex_t Lock = STREAM_LOCK;
    for (Stream = Standard; Stream < Standard + 3; ++Stream)
        Stream->Lock = Lock;
    for (Stream = Streams; Stream; Stream = Stream->Next)
        Stream->Lock = Lock;
}

static int
StreamMode(const char *Mode)
{
    int Flags;
    switch (*Mode++)
    {
        case 'r':
            Flags = O_RDONLY;
            break;
        case 'w':
            Flags = O_WRONLY | O_CREAT | O_TRUNC;
            break;
        case 'a':
            Flags = O_WRONLY | O_CREAT | O_APPEND;
            break;
        default:
            errno = EINVAL;
            return -1;
    }
    for (; *Mode; ++Mode)
    {
        switch (*Mode)
        {
            case '+':
                Flags = (Flags & ~O_ACCMODE) | O_RDWR;
                break;
            case 'b':
                break;
            case 'x':
                Flags |= O_EXCL;
                break;
            case 'e':
                Flags |= O_CLOEXEC;
                break;
            default:
                errno = EINVAL;
                return -1;
        }
    }
    return Flags;
}

FILE *
fdopen(int Number, const char *Mode)
{
    FILE *Stream;
    int Flags = StreamMode(Mode), Current;
    if (Flags < 0)
        return NULL;
    Current = fcntl(Number, F_GETFL);
    if (Current < 0)
        return NULL;
    if ((Current & O_ACCMODE) != O_RDWR && (Current & O_ACCMODE) != (Flags & O_ACCMODE))
    {
        errno = EINVAL;
        return NULL;
    }
    Stream = calloc(1, sizeof(*Stream));
    if (Stream)
    {
        Stream->Number = Number;
        Stream->Lock.Type = PTHREAD_MUTEX_RECURSIVE;
        pthread_mutex_lock(&PsxLock);
        Stream->Next = Streams;
        Streams = Stream;
        pthread_mutex_unlock(&PsxLock);
    }
    return Stream;
}

FILE *
fopen(const char *Path, const char *Mode)
{
    int Flags = StreamMode(Mode), Number;
    FILE *Stream;
    if (Flags < 0)
        return NULL;
    Number = open(Path, Flags, 0666);
    if (Number < 0)
        return NULL;
    Stream = fdopen(Number, Mode);
    if (!Stream)
        close(Number);
    return Stream;
}

int
fileno(FILE *Stream)
{
    int Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = Stream->Number;
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

int
fclose(FILE *Stream)
{
    int Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = close(Stream->Number);
    Stream->Number = -1;
    pthread_mutex_unlock(&Stream->Lock);
    if (Stream != stdin && Stream != stdout && Stream != stderr)
    {
        FILE **Link;
        pthread_mutex_lock(&PsxLock);
        for (Link = &Streams; *Link != Stream; Link = &(*Link)->Next)
            ;
        *Link = Stream->Next;
        pthread_mutex_unlock(&PsxLock);
        free(Stream);
    }
    return Result;
}

int
fflush(FILE *Stream)
{
    /* No user-space buffer. */
    return Stream && fcntl(fileno(Stream), F_GETFD) < 0 ? EOF : 0;
}

int
feof(FILE *Stream)
{
    int Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = Stream->End;
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

int
ferror(FILE *Stream)
{
    int Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = Stream->Error;
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

void
clearerr(FILE *Stream)
{
    pthread_mutex_lock(&Stream->Lock);
    Stream->End = Stream->Error = 0;
    pthread_mutex_unlock(&Stream->Lock);
}

static size_t
Transfer(FILE *Stream, void *Buffer, size_t Size, size_t Count, int Write)
{
    size_t Done = 0;
    ssize_t Result;
    if (!Size || !Count || (!Write && Stream->End))
        return 0;
    if (Count > (size_t)-1 / Size)
    {
        errno = EOVERFLOW;
        Stream->Error = 1;
        return 0;
    }
    while (Done < Size * Count)
    {
        if (Write)
            Result = write(Stream->Number, (char *)Buffer + Done, Size * Count - Done);
        else
            Result = read(Stream->Number, (char *)Buffer + Done, Size * Count - Done);
        if (Result <= 0)
        {
            if (Result < 0 || Write)
                Stream->Error = 1;
            else
                Stream->End = 1;
            break;
        }
        Done += Result;
    }
    return Done / Size;
}

size_t
fread(void *Buffer, size_t Size, size_t Count, FILE *Stream)
{
    size_t Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = Transfer(Stream, Buffer, Size, Count, 0);
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

size_t
fwrite(const void *Buffer, size_t Size, size_t Count, FILE *Stream)
{
    size_t Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = Transfer(Stream, (void *)Buffer, Size, Count, 1);
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

int
fgetc(FILE *Stream)
{
    unsigned char Byte;
    return fread(&Byte, 1, 1, Stream) ? Byte : EOF;
}

int
getc(FILE *Stream)
{
    return fgetc(Stream);
}

int
getchar(void)
{
    return fgetc(stdin);
}

int
fputc(int Character, FILE *Stream)
{
    unsigned char Byte = Character;
    return fwrite(&Byte, 1, 1, Stream) ? Byte : EOF;
}

int
putc(int Character, FILE *Stream)
{
    return fputc(Character, Stream);
}

int
putchar(int Character)
{
    return fputc(Character, stdout);
}

int
fputs(const char *Text, FILE *Stream)
{
    size_t Length = strlen(Text);
    return fwrite(Text, 1, Length, Stream) == Length ? 0 : EOF;
}

static int
PutsLocked(const char *Text)
{
    return fputs(Text, stdout) == EOF ? EOF : putchar('\n');
}

int
puts(const char *Text)
{
    int Result;
    pthread_mutex_lock(&stdout->Lock);
    Result = PutsLocked(Text);
    pthread_mutex_unlock(&stdout->Lock);
    return Result;
}

static char *
FgetsLocked(char *Buffer, int Capacity, FILE *Stream)
{
    int i = 0, Character;
    if (Capacity <= 0)
        return NULL;
    while (i < Capacity - 1)
    {
        Character = fgetc(Stream);
        if (Character == EOF)
        {
            if (!i || ferror(Stream))
                return NULL;
            break;
        }
        Buffer[i++] = Character;
        if (Character == '\n')
            break;
    }
    Buffer[i] = 0;
    return Buffer;
}

char *
fgets(char *Buffer, int Capacity, FILE *Stream)
{
    char *Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = FgetsLocked(Buffer, Capacity, Stream);
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

static int
FseekLocked(FILE *Stream, long Offset, int Origin)
{
    if (lseek(Stream->Number, Offset, Origin) < 0)
        return -1;
    Stream->End = 0;
    return 0;
}

int
fseek(FILE *Stream, long Offset, int Origin)
{
    int Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = FseekLocked(Stream, Offset, Origin);
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

static long
FtellLocked(FILE *Stream)
{
    off_t Position = lseek(Stream->Number, 0, SEEK_CUR);
    if (Position > LONG_MAX)
    {
        errno = EOVERFLOW;
        return -1;
    }
    return (long)Position;
}

long
ftell(FILE *Stream)
{
    long Result;
    pthread_mutex_lock(&Stream->Lock);
    Result = FtellLocked(Stream);
    pthread_mutex_unlock(&Stream->Lock);
    return Result;
}

void
rewind(FILE *Stream)
{
    pthread_mutex_lock(&Stream->Lock);
    fseek(Stream, 0, SEEK_SET);
    clearerr(Stream);
    pthread_mutex_unlock(&Stream->Lock);
}

static int
Format(char **Text, const char *Pattern, va_list Args)
{
    char *Buffer = NULL, *Next;
    int Count;
    size_t Capacity = 256;
    va_list Copy;

    do
    {
        Next = realloc(Buffer, Capacity);
        if (!Next)
        {
            free(Buffer);
            return -1;
        }
        Buffer = Next;
        va_copy(Copy, Args);
        Count = _vsnprintf(Buffer, Capacity, Pattern, Copy);
        va_end(Copy);
        if (Count >= 0 && (size_t)Count < Capacity)
        {
            *Text = Buffer;
            return Count;
        }
        Capacity *= 2;
    } while (Capacity <= INT_MAX);
    free(Buffer);
    errno = EOVERFLOW;
    return -1;
}

int
vsnprintf(char *Buffer, size_t Size, const char *Pattern, va_list Args)
{
    char *Text;
    int Count = Format(&Text, Pattern, Args);
    if (Count < 0)
        return -1;
    if (Size)
    {
        size_t Copy = (size_t)Count < Size ? (size_t)Count : Size - 1;
        memcpy(Buffer, Text, Copy);
        Buffer[Copy] = 0;
    }
    free(Text);
    return Count;
}

int
snprintf(char *Buffer, size_t Size, const char *Pattern, ...)
{
    va_list Args;
    int Count;
    va_start(Args, Pattern);
    Count = vsnprintf(Buffer, Size, Pattern, Args);
    va_end(Args);
    return Count;
}

int
vfprintf(FILE *Stream, const char *Pattern, va_list Args)
{
    char *Text;
    int Count = Format(&Text, Pattern, Args);
    if (Count < 0)
        return -1;
    if (fwrite(Text, 1, Count, Stream) != (size_t)Count)
        Count = -1;
    free(Text);
    return Count;
}

int
fprintf(FILE *Stream, const char *Pattern, ...)
{
    va_list Args;
    int Count;
    va_start(Args, Pattern);
    Count = vfprintf(Stream, Pattern, Args);
    va_end(Args);
    return Count;
}

int
printf(const char *Pattern, ...)
{
    va_list Args;
    int Count;
    va_start(Args, Pattern);
    Count = vfprintf(stdout, Pattern, Args);
    va_end(Args);
    return Count;
}

int
vprintf(const char *Pattern, va_list Args)
{
    return vfprintf(stdout, Pattern, Args);
}

void
perror(const char *Prefix)
{
    int Error = errno;
    fprintf(stderr, "%s%s%s\n", Prefix ? Prefix : "", Prefix && *Prefix ? ": " : "", strerror(Error));
    errno = Error;
}
