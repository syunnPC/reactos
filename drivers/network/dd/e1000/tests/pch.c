/*
 * SPDX-License-Identifier: GPL-2.0-or-later
 * Exercise the production init, TX and RX paths with memory-backed CSRs.
 * From drivers/network/dd/e1000 run
 * clang -fsanitize=address,undefined -I. -I../../../../sdk/include/host tests/pch.c -o /tmp/w13-net-pch
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define E1000_HOST_TEST
#define _E1000_PCH_
#define NTAPI
#define IN
#define OUT
#define _In_
#define C_ASSERT(x) _Static_assert(x, #x)
#define ASSERT(x) do { if (!(x)) { fprintf(stderr, "failed at %d: %s\n", __LINE__, #x); abort(); } } while (0)
#define ARRAYSIZE(a) (sizeof(a) / sizeof(*(a)))
#define TRUE 1
#define FALSE 0
typedef unsigned char UCHAR, BOOLEAN, *PUCHAR, *PBOOLEAN;
typedef char *PCHAR;
typedef uint16_t USHORT;
typedef uint32_t ULONG, UINT, NDIS_STATUS, NDIS_OID;
typedef int32_t LONG;
typedef uint64_t UINT64;
typedef size_t SIZE_T;
typedef void VOID, *PNDIS_PACKET, *NDIS_HANDLE;

#include "../e1000hw.h"

typedef union
{
    struct { ULONG LowPart, HighPart; };
    UINT64 QuadPart;
} PHYSICAL_ADDRESS;
typedef struct
{
    ULONG NumberOfElements;
    struct { PHYSICAL_ADDRESS Address; ULONG Length; } Elements[1];
} *PSCATTER_GATHER_LIST;
typedef struct
{
    USHORT VendorID, DeviceID;
    E1000_FAMILY Family;
    BOOLEAN Powered, TxFull;
    ULONG PacketFilter, CurrentTxDesc, LastTxDesc, MediaState, LinkSpeedMbps;
    ULONG InterruptPending, InterruptMask, ReceiveBufferEntrySize, MulticastListSize;
    struct { UCHAR MacAddress[6]; } MulticastList[16];
    PHYSICAL_ADDRESS TransmitDescriptorsPa, ReceiveDescriptorsPa;
    E1000_RECEIVE_DESCRIPTOR ReceiveDescriptors[NUM_RECEIVE_DESCRIPTORS];
    E1000_TRANSMIT_DESCRIPTOR TransmitDescriptors[NUM_TRANSMIT_DESCRIPTORS];
    PNDIS_PACKET TransmitPackets[NUM_TRANSMIT_DESCRIPTORS];
    E1000_RCVBUF_SIZE ReceiveBufferType;
    UCHAR ReceiveBuffer[2048 * NUM_RECEIVE_DESCRIPTORS];
} E1000_ADAPTER, *PE1000_ADAPTER;

enum
{
    NDIS_STATUS_SUCCESS, NDIS_STATUS_FAILURE, NDIS_STATUS_PENDING, NDIS_STATUS_RESOURCES,
    NDIS_STATUS_INVALID_DATA, NDIS_STATUS_MEDIA_CONNECT, NDIS_STATUS_MEDIA_DISCONNECT,
    NdisMediaStateConnected, NdisMediaStateDisconnected
};
#define NDIS_PACKET_TYPE_ALL_MULTICAST 1
#define NDIS_PACKET_TYPE_PROMISCUOUS 2
#define NDIS_PACKET_TYPE_MAC_FRAME 4
#define NDIS_PACKET_TYPE_BROADCAST 8
#define MAXIMUM_FRAME_SIZE 1522
#define NDIS_PER_PACKET_INFO_FROM_PACKET(p, i) (p)
#define RtlCopyMemory memcpy
#define KeMemoryBarrier() __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define _InterlockedExchange(p, v) __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST)
#define _InterlockedOr(p, v) __atomic_fetch_or(p, v, __ATOMIC_SEQ_CST)

static ULONG Registers[32768], Wait, Received, Sent;
static BOOLEAN Stuck, Reset;
static E1000_ADAPTER Nic;
#define NdisMSleep NdisStallExecution
static void NdisStallExecution(ULONG Us) { Wait += Us; }
static void E1000ReadUlong(PE1000_ADAPTER Adapter, ULONG Offset, ULONG *Value)
{
    ASSERT(Offset != E1000_REG_EERD);
    *Value = Registers[Offset / 4];
    if (Offset == E1000_REG_ICR)
        Registers[Offset / 4] = 0;
}
static void E1000WriteUlong(PE1000_ADAPTER Adapter, ULONG Offset, ULONG Value)
{
    ASSERT(Offset != E1000_REG_EERD);
    if (Offset == E1000_REG_CTRL && (Value & E1000_CTRL_RST))
    {
        ASSERT(Registers[E1000_REG_EXTCNF_CTRL / 4] & E1000_EXTCNF_SWFLAG);
        ASSERT(Registers[E1000_REG_IMC / 4] == UINT32_MAX);
        ASSERT(!(Registers[E1000_REG_RCTL / 4] & E1000_RCTL_EN));
        ASSERT(!(Registers[E1000_REG_TCTL / 4] & E1000_TCTL_EN));
        ASSERT(!!(Value & E1000_CTRL_PHY_RST) == !!(Registers[E1000_REG_FWSM / 4] & E1000_FWSM_RSPCIPHY));
        Reset = TRUE;
        if (!Stuck)
        {
            Registers[E1000_REG_EXTCNF_CTRL / 4] &= ~E1000_EXTCNF_SWFLAG;
            Value = 0;
        }
    }
    Registers[Offset / 4] = Value;
}
#define E1000WriteIoUlong(...) abort()
#define NICDisableInterrupts(a) E1000WriteUlong(a, E1000_REG_IMC, UINT32_MAX)
#define NdisMIndicateStatus(...)
#define NdisMIndicateStatusComplete(...)
#define NdisMEthIndicateReceive(h, c, b, n, p, l, t) do { ASSERT((t) == 46); ++Received; } while (0)
#define NdisMEthIndicateReceiveComplete(...)
#define NdisMSendComplete(h, packet, status) do { ASSERT((packet) == &Nic); ++Sent; } while (0)
NDIS_STATUS NICSoftReset(PE1000_ADAPTER Adapter);
#include "../hardware.c"
#include "../send.c"
#include "../interrupt.c"

int main(void)
{
    UCHAR Mac[6];
    BOOLEAN Handled, Queue;
    PHYSICAL_ADDRESS Packet = {.QuadPart = 0x98765430};
    Nic.VendorID = 0x8086;
    Nic.DeviceID = 0x1502;
    ASSERT(NICRecognizeHardware(&Nic) && Nic.Family == E1000Pch);
    Registers[E1000_REG_EXTCNF_CTRL / 4] = E1000_EXTCNF_SWFLAG;
    ASSERT(NICPowerOn(&Nic) != 0 && !Reset && Wait <= 50000);
    ASSERT(Registers[E1000_REG_EXTCNF_CTRL / 4] == E1000_EXTCNF_SWFLAG);
    Registers[E1000_REG_EXTCNF_CTRL / 4] = 0;
    Wait = 0;
    Registers[E1000_REG_STATUS / 4] = E1000_STATUS_GIO_MASTER_ENABLE;
    ASSERT(NICPowerOn(&Nic) != 0 && !Reset && Wait <= 80000);
    ASSERT(!Registers[E1000_REG_EXTCNF_CTRL / 4]);
    Registers[E1000_REG_STATUS / 4] = Wait = 0;
    Stuck = TRUE;
    ASSERT(NICPowerOn(&Nic) != 0 && Reset && Wait <= 80000);
    ASSERT(!Registers[E1000_REG_EXTCNF_CTRL / 4]);
    Stuck = Reset = FALSE;
    Registers[E1000_REG_CTRL / 4] = 0;
    Registers[E1000_REG_FWSM / 4] = E1000_FWSM_RSPCIPHY;
    Registers[E1000_REG_RAH / 4] = E1000_RAH_AV;
    ASSERT(NICGetPermanentMacAddress(&Nic, Mac) == NDIS_STATUS_INVALID_DATA);
    Registers[E1000_REG_RAL / 4] = 0x44332202;
    Registers[E1000_REG_RAH / 4] |= 0x6655;
    ASSERT(!NICPowerOn(&Nic) && Reset && !Registers[E1000_REG_EXTCNF_CTRL / 4]);
    ASSERT(!NICGetPermanentMacAddress(&Nic, Mac) && !memcmp(Mac, "\x02\x22\x33\x44\x55\x66", 6));
    ASSERT(!NICUpdateMulticastList(&Nic) && Registers[E1000_REG_RAL / 4] == 0x44332202);
    Nic.TransmitDescriptorsPa.QuadPart = 0x100002000;
    Nic.ReceiveDescriptorsPa.QuadPart = 0x100004000;
    Nic.ReceiveBufferEntrySize = RcvBufAllocationSize(E1000_RCVBUF_2048);
    Nic.PacketFilter = NDIS_PACKET_TYPE_BROADCAST;
    ASSERT(!NICEnableTxRx(&Nic));
    ASSERT(Registers[E1000_REG_TDBAH / 4] == 1 && Registers[E1000_REG_TDBAL / 4] == 0x2000);
    ASSERT(Registers[E1000_REG_RDBAH / 4] == 1 && Registers[E1000_REG_RDBAL / 4] == 0x4000);
    ASSERT(Registers[E1000_REG_TDLEN / 4] == sizeof(Nic.TransmitDescriptors));
    ASSERT(Registers[E1000_REG_RDLEN / 4] == sizeof(Nic.ReceiveDescriptors));
    ASSERT(Registers[E1000_REG_RDT / 4] == NUM_RECEIVE_DESCRIPTORS - 1);
    ASSERT(Registers[E1000_REG_RCTL / 4] & E1000_RCTL_EN);
    ASSERT(Registers[E1000_REG_TCTL / 4] & E1000_TCTL_EN);
    Nic.TransmitPackets[0] = &Nic;
    ASSERT(!NICTransmitPacket(&Nic, Packet, 60));
    ASSERT(Registers[E1000_REG_TDT / 4] == 1 && Nic.TransmitDescriptors[0].Address == Packet.QuadPart);
    Nic.TransmitDescriptors[0].Status = E1000_TDESC_STATUS_DD;
    Nic.ReceiveDescriptors[0].Address = 0x200000;
    Nic.ReceiveDescriptors[0].Length = 60;
    Nic.ReceiveDescriptors[0].Status = Nic.ReceiveDescriptors[1].Status = 3;
    Registers[E1000_REG_RDH / 4] = 2;
    Registers[E1000_REG_STATUS / 4] = E1000_STATUS_LU | (2U << E1000_STATUS_SPEEDSHIFT);
    Nic.InterruptMask = E1000_IMS_LSC | E1000_IMS_TXDW | E1000_IMS_RXT0;
    Registers[E1000_REG_ICR / 4] = Nic.InterruptMask;
    MiniportISR(&Handled, &Queue, &Nic);
    ASSERT(Handled && Queue);
    MiniportHandleInterrupt(&Nic);
    ASSERT(Nic.LinkSpeedMbps == 1000 && Sent == 1 && Received == 1);
    ASSERT(Registers[E1000_REG_RDT / 4] == 1 && !Nic.ReceiveDescriptors[0].Status);
    /* Exercise a full batch of completions across the ring boundary. */
    for (ULONG i = 1; i < NUM_TRANSMIT_DESCRIPTORS; ++i)
    {
        ASSERT(!Nic.TxFull);
        Nic.TransmitPackets[i] = &Nic;
        ASSERT(!NICTransmitPacket(&Nic, Packet, 60));
        Nic.TransmitDescriptors[i].Status = E1000_TDESC_STATUS_DD;
    }
    ASSERT(Nic.TxFull && Registers[E1000_REG_TDT / 4] == 0);
    Registers[E1000_REG_STATUS / 4] = 0;
    Registers[E1000_REG_ICR / 4] = E1000_IMS_TXDW | E1000_IMS_LSC;
    MiniportISR(&Handled, &Queue, &Nic);
    ASSERT(Handled && Queue);
    MiniportHandleInterrupt(&Nic);
    ASSERT(!Nic.LinkSpeedMbps && Nic.MediaState == NdisMediaStateDisconnected);
    ASSERT(!Nic.TxFull && !Nic.LastTxDesc && Sent == NUM_TRANSMIT_DESCRIPTORS);
    MiniportISR(&Handled, &Queue, &Nic);
    ASSERT(!Handled && !Queue);
    ASSERT(!NICDisableTxRx(&Nic));
    ASSERT(!(Registers[E1000_REG_CTRL_EXT / 4] & E1000_CTRL_EXT_DRV_LOAD));
    puts("82579LM simulated reset, MAC, DMA and interrupt paths passed");
    return 0;
}
