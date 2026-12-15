/*
 * PROJECT:     ReactOS POSIX subsystem
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Stream and pipeline test
 */

#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

int
main(int argc, char **argv)
{
    char Buffer[4096];
    ssize_t Count, Offset, Written;
    int File, i = 1;

    do
    {
        File = argc == 1 ? STDIN_FILENO : open(argv[i], O_RDONLY);
        if (File < 0)
        {
            perror(argv[i]);
            return 1;
        }
        while ((Count = read(File, Buffer, sizeof(Buffer))) > 0)
        {
            for (Offset = 0; Offset < Count; Offset += Written)
            {
                Written = write(STDOUT_FILENO, Buffer + Offset, Count - Offset);
                if (Written <= 0)
                    return 1;
            }
        }
        if (Count < 0 || close(File) < 0)
            return 1;
    } while (++i < argc);
    return 0;
}
