#include "pch.h"

#ifndef __cplusplus
#include "user/ntuser/session.h"
#endif

/* Headers that shouldn't be precompiled due to GCC bugs */
/* Probe and capture */
#include <reactos/probe.h>

#ifdef __cplusplus
#undef NULL
#define NULL nullptr
#endif
