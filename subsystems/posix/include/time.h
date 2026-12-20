/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

#include "sys/types.h"

#ifndef _TIMESPEC_DEFINED
#define _TIMESPEC_DEFINED
struct timespec
{
    time_t tv_sec;
    long tv_nsec;
};
#endif

#define CLOCK_REALTIME 0
#define CLOCK_MONOTONIC 1
int clock_gettime(int, struct timespec *);
