/*
 * PROJECT:     ReactOS Intel Gen6 display miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Sandy Bridge CPU and Cougar Point display engine
 */

#pragma once

#include <ntifs.h>
#include <reactos/drivers/blue/provider.h>

#define G6_ENABLE        0x80000000u
#define G6_RUNNING       0x40000000u
#define G6_VGA           0x41000
#define G6_LVDS          0xe1180
#define G6_ADPA          0xe1100
#define G6_DP_B          0xe4100
#define G6_DPLL_SEL      0xc7000
#define G6_PP_STATUS     0xc7200
#define G6_PP_CONTROL    0xc7204
#define G6_PP_UNLOCK     0xabcd0000u
#define G6_PIPE_CONF     0x70008
#define G6_PIPE_FRAME    0x70040
#define G6_SOURCE        0x6001c
/* Sandy Bridge PRM, Vol. 3 Part 2, sections 4.6 and 4.7. */
#define G6_CUR_CTL(p)    (0x70080 + (p) * 0x40)
#define G6_CUR_BASE(p)   (0x70084 + (p) * 0x40)
#define G6_CUR_POS(p)    (0x70088 + (p) * 0x40)
#define G6_CUR_ARGB      0x27
#define G6_CUR_SIZE      64
#define G6_CUR_BYTES     (G6_CUR_SIZE * G6_CUR_SIZE * 4)
#define G6_PLANE         0x70180
#define G6_LINOFF        0x70184
#define G6_STRIDE        0x70188
#define G6_SURFACE       0x7019c
#define G6_TILEOFF       0x701a4
#define G6_PF_CTL        0x68080
#define G6_PF_POS        0x68070
#define G6_PF_SIZE       0x68074
#define G6_TX            0x60100
#define G6_RX            0xf000c
#define G6_RX_IIR        0xf0014
#define G6_RX_IMR        0xf0018
#define G6_RX_TU         0xf0030
#define G6_TRANS         0xf0008
#define G6_TRANS_DP      0xe0300
#define G6_GGTT          0x200000
#define G6_MMIO_SIZE     0x400000
#define G6_BOOT          MAXULONG
#define G6_MAX_MODES     48

typedef struct _G6_TIMING
{
    ULONG Clock;
    ULONG Reg[6];
    ULONG Sync;
} G6_TIMING;

typedef struct _G6_MODE
{
    BOOT_DISPLAY_MODE Info;
    G6_TIMING Timing;
} G6_MODE;

typedef struct _G6_STATE
{
    ULONG Vga, Plane, Stride, Offset, Tile, Surface, Source, Cursor, CursorBase, CursorPos;
    ULONG Fitter, Position, Size, Pipe, Trans, Tx, Rx, Tu, Port, TransDp;
    ULONG Cpu[6], Pch[6], FdiRatio[4], DpRatio[4];
    ULONG Dpll, Select, Fp0, Fp1, Watermark, LowPower[3];
    ULONG Power, Pwm[4];
    UCHAR Sequencer;
} G6_STATE;

typedef enum _G6_GTT_PASS
{
    G6GttFree,
    G6GttScratch,
    G6GttReclaim,
    G6GttReclaimAny
} G6_GTT_PASS;

typedef struct _G6_CURSOR
{
    ULONG Width, Height;
    SHORT X, Y;
    BOOLEAN Enabled;
    ULONG Image[G6_CUR_SIZE][G6_CUR_SIZE];
} G6_CURSOR;

typedef struct _G6_DEVICE
{
    PCWSTR Stage;
    USHORT DeviceId, Ggc;
    ULONG Bridge, ProbeError;
    PUCHAR Registers;
    PUCHAR Pixels;
    PHYSICAL_ADDRESS Mmio, Aperture;
    PMDL Pages;
    PULONG SavedPtes;
    ULONG Address, Length, GttLength, ApertureSize, StolenSize, StolenBase, ScratchPte;
    G6_GTT_PASS GttPass;
    ULONG PteFirst, PteLast, PteIndex, PteWanted, PteRead;
    ULONG Connector, Port, Pipe, Pll, Revision;
    ULONG MappingFlags, MappingCount;
    ULONG PanelDelays[3], Reference, FirmwareClock;
    UCHAR Edid[128], Caps[16], DpConfig[2];
    BOOLEAN HasEdid, PagesInstalled, SharedPll, NativeOwner, Win32Owner, Ready;
    KMUTEX Lock;
    G6_STATE Boot;
    G6_CURSOR Cursor;
    G6_MODE Modes[G6_MAX_MODES];
    ULONG Count, Current, Previous, Resume;
    PUCHAR Backup;
    ULONG PowerState;
} G6_DEVICE, *PG6_DEVICE;

ULONG G6Read(_In_ PG6_DEVICE Device, _In_ ULONG Register);
VOID G6Write(_In_ PG6_DEVICE Device, _In_ ULONG Register, _In_ ULONG Value);
VOID G6Delay(_In_ ULONG Microseconds);
UCHAR G6ReadSequencer(VOID);
VOID G6WriteSequencer(_In_ UCHAR Value);
BOOLEAN G6Frame(_In_ PG6_DEVICE Device);
BOOLEAN G6Wait(_In_ PG6_DEVICE Device, _In_ ULONG Register, _In_ ULONG Mask, _In_ ULONG Value, _In_ ULONG Timeout);
BOOLEAN G6Discover(_Inout_ PG6_DEVICE Device);
BOOLEAN G6Connected(_In_ PG6_DEVICE Device);
BOOLEAN G6LinkReady(_In_ PG6_DEVICE Device);
BOOLEAN G6TrainDp(_In_ PG6_DEVICE Device, _In_ ULONG Port);
BOOLEAN G6BuildModes(_Inout_ PG6_DEVICE Device);
BOOLEAN G6SetMode(_Inout_ PG6_DEVICE Device, _In_ ULONG Index);
ULONG G6Stride(_In_ ULONG Width);
ULONG G6Pte(_In_ ULONGLONG Physical);
BOOLEAN G6MapPages(_Inout_ PG6_DEVICE Device, _In_ PPFN_NUMBER Pages);
BOOLEAN G6InstallPages(_Inout_ PG6_DEVICE Device, _In_ PPFN_NUMBER Pages);
VOID G6UnmapPages(_Inout_ PG6_DEVICE Device);
