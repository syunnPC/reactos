/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 */

static volatile long Divisor = 3;

long
Sum(long A, long B, long C, long D, long E, long F, long G, long H, long I, long J)
{
    return A + B + C + D + E + F + G + H + I + J + 9 / Divisor - 3;
}
