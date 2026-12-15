/*
 * PROJECT:     ReactOS NVMe Miniport
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     Host tests for NVMe wire formats and DMA descriptors
 */

#include <assert.h>
#include <stdint.h>
#include <stddef.h>
#include <string.h>

typedef uint8_t UCHAR, BOOLEAN;
typedef uint16_t USHORT;
typedef uint32_t ULONG;
typedef uint64_t ULONGLONG;
typedef struct
{
    struct
    {
        ULONGLONG QuadPart;
    } PhysicalAddress;
    ULONG Length;
} STOR_SCATTER_GATHER_ELEMENT, *PSTOR_SCATTER_GATHER_ELEMENT;

#define TRUE 1
#define FALSE 0
#define FORCEINLINE static inline
#define C_ASSERT(Expression) _Static_assert(Expression, #Expression)
#define RtlCopyMemory memcpy

#include "../protocol.h"

static void
TestNamespace(void)
{
    UCHAR Identify[4096] = {0};
    NVME_NAMESPACE Ns;

    Identify[4] = 2;
    Identify[8] = 1;
    Identify[25] = 1;
    Identify[26] = 1;
    Identify[134] = 12;
    assert(NvmeDecodeNamespace(&Ns, 19, Identify));
    assert(Ns.Id == 19 && Ns.Blocks == 0x200000000ULL && Ns.BlockShift == 12);
    assert(NvmeInRange(&Ns, 0x1fffffffeULL, 2));
    assert(!NvmeInRange(&Ns, 0x1fffffffeULL, 3));
    assert(!NvmeInRange(&Ns, UINT64_MAX, 2));
    Identify[132] = 8;
    assert(!NvmeDecodeNamespace(&Ns, 19, Identify));
    Identify[132] = 0;
    Identify[26] = 2;
    assert(!NvmeDecodeNamespace(&Ns, 19, Identify));
    Identify[26] = 0;
    Identify[130] = 9;
    assert(NvmeDecodeNamespace(&Ns, 1, Identify) && Ns.BlockShift == 9);
    Identify[25] = 16;
    Identify[26] = 0x20;
    Identify[194] = 12;
    assert(NvmeDecodeNamespace(&Ns, 7, Identify) && Ns.BlockShift == 12);
    Identify[8] = 0;
    assert(!NvmeDecodeNamespace(&Ns, 1, Identify));
}

static void
TestPrp(void)
{
    STOR_SCATTER_GATHER_ELEMENT Sg[] = {{{0x100000200ULL}, 0x1e00}, {{0xb000}, 4096}, {{0x8000}, 4096}};
    NVME_COMMAND Cmd = {0};
    ULONGLONG List[3] = {0};

    assert(NvmeBuildPrp(&Cmd, Sg, 3, 3584, 4096, List, 0x7000, 3));
    assert(Cmd.Prp1 == 0x100000200ULL && Cmd.Prp2 == 0);
    assert(NvmeBuildPrp(&Cmd, Sg, 3, 4096, 4096, List, 0x7000, 3));
    assert(Cmd.Prp2 == 0x100001000ULL);
    assert(NvmeBuildPrp(&Cmd, Sg, 3, 0x3e00, 4096, List, 0x7000, 3));
    assert(Cmd.Prp2 == 0x7000);
    assert(List[0] == 0x100001000ULL && List[1] == 0xb000 && List[2] == 0x8000);
    assert(!NvmeBuildPrp(&Cmd, Sg, 3, 0x3e00, 4096, List, 0x7000, 2));
    assert(!NvmeBuildPrp(&Cmd, Sg, 3, 0x4000, 4096, List, 0x7000, 3));
    assert(!NvmeBuildPrp(&Cmd, Sg, 3, 0, 4096, List, 0x7000, 3));
    assert(NvmeBuildPrp(&Cmd, Sg, 3, 0x1e00, 8192, List, 0x7000, 3));
    assert(Cmd.Prp2 == 0);
    Sg[1].PhysicalAddress.QuadPart++;
    assert(!NvmeBuildPrp(&Cmd, Sg, 3, 8192, 4096, List, 0x7000, 3));
    Sg[0].Length = 1024;
    assert(!NvmeBuildPrp(&Cmd, Sg, 3, 4096, 4096, List, 0x7000, 3));
}

static void
TestQueue(void)
{
    NVME_QUEUE Queue = {0};
    NVME_COMMAND Cmd = {0};
    NVME_COMPLETION Ring[3] = {0};

    Queue.Cq = Ring;
    Queue.Depth = 3;
    Queue.Phase = 1;
    assert(!NvmeReady(&Queue));
    Ring[0].Status = 1;
    Ring[1].Status = 0x503;
    Ring[2].Status = 1;
    assert(NvmeReady(&Queue));
    NvmeAdvance(&Queue);
    assert(NvmeReady(&Queue) && Queue.Head == 1);
    NvmeAdvance(&Queue);
    NvmeAdvance(&Queue);
    assert(!NvmeReady(&Queue) && Queue.Head == 0 && Queue.Phase == 0);
    Ring[0].Status = 0;
    assert(NvmeReady(&Queue));

    NvmeSetTransfer(&Cmd, 0x123456789abcdef0ULL, 65536, TRUE);
    assert(Cmd.Dword10 == 0x9abcdef0 && Cmd.Dword11 == 0x12345678);
    assert(Cmd.Dword12 == 0x4000ffff);
    NvmeSetTransfer(&Cmd, 5, 1, FALSE);
    assert(!Cmd.Dword11 && !Cmd.Dword12);
}

int
main(void)
{
    TestNamespace();
    TestPrp();
    TestQueue();
    return 0;
}
