/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "types.h"
#include "../string.h"

#ifndef _TIMEVAL_DEFINED
#define _TIMEVAL_DEFINED
struct timeval
{
    time_t tv_sec;
    long tv_usec;
};
#endif

#define FD_SETSIZE 1024
typedef struct { unsigned Bits[FD_SETSIZE / 32]; } fd_set;
#define FD_ZERO(s) memset((s), 0, sizeof(fd_set))
#define FD_SET(n, s) ((s)->Bits[(n) / 32] |= 1U << ((n) % 32))
#define FD_CLR(n, s) ((s)->Bits[(n) / 32] &= ~(1U << ((n) % 32)))
#define FD_ISSET(n, s) (!!((s)->Bits[(n) / 32] & (1U << ((n) % 32))))

int select(int, fd_set *, fd_set *, fd_set *, struct timeval *);
