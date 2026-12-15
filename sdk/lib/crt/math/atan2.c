/*
 * PROJECT:     ReactOS CRT library
 * LICENSE:     MIT (https://spdx.org/licenses/MIT)
 * PURPOSE:     Portable implementation of atan2
 */

#include "libm.h"

double
__cdecl
atan2(double y, double x)
{
    static const double Pi = 0x1.921fb54442d18p+1;
    static const double PiLow = 0x1.1a62633145c07p-53;
    double Angle;
    double AbsX = fabs(x);
    double AbsY = fabs(y);

    if (isnan(x) || isnan(y))
        return x + y;

    if (y == 0.0)
        Angle = signbit(x) ? Pi : 0.0;
    else if (x == 0.0)
        Angle = Pi / 2;
    else if (AbsX == AbsY)
        Angle = signbit(x) ? 3 * Pi / 4 : Pi / 4;
    else if (AbsY > AbsX)
    {
        /* Reduce to the smaller ratio to avoid overflow. */
        double Offset = atan(AbsX / AbsY);
        Angle = Pi / 2 + (PiLow / 2 + (signbit(x) ? Offset : -Offset));
    }
    else
    {
        Angle = atan(AbsY / AbsX);
        if (signbit(x))
            Angle = Pi + (PiLow - Angle);
    }

    return signbit(y) ? -Angle : Angle;
}
