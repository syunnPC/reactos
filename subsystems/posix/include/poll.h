/* SPDX-License-Identifier: GPL-2.0-or-later */
#pragma once

typedef unsigned long nfds_t;

struct pollfd
{
    int fd;
    short events, revents;
};

#define POLLIN 0x01
#define POLLPRI 0x02
#define POLLOUT 0x04
#define POLLERR 0x08
#define POLLHUP 0x10
#define POLLNVAL 0x20

int poll(struct pollfd *, nfds_t, int);
