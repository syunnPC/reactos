/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

static volatile long Bias = 7;
static volatile long Buffer[8192];
volatile long *volatile Result = &Buffer[8191];

static long
AddBias(long Value)
{
    Buffer[8191] = Value + Bias;
    return Buffer[8191];
}

long (*volatile Callback)(long) = AddBias;
