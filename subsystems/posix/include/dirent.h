/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "sys/types.h"

typedef struct _DIR DIR;

struct dirent
{
    ino_t d_ino;
    char d_name[3 * 255 + 1];
};

DIR *opendir(const char *);
DIR *fdopendir(int);
int dirfd(DIR *);
struct dirent *readdir(DIR *);
void rewinddir(DIR *);
int closedir(DIR *);
