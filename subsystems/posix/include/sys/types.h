/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include <stddef.h>

#ifndef _TIME_T_DEFINED
#define _TIME_T_DEFINED
#ifdef _USE_32BIT_TIME_T
typedef long time_t;
#else
typedef long long time_t;
#endif
#endif

typedef ptrdiff_t ssize_t;
typedef long long off_t;
typedef unsigned long long ino_t;
typedef unsigned long dev_t;
typedef unsigned long uid_t;
typedef unsigned long gid_t;
typedef unsigned int mode_t;
typedef unsigned long nlink_t;
typedef int pid_t;
typedef struct _PSX_THREAD *pthread_t;
