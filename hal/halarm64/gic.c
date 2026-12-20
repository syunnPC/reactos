/*
 * PROJECT:     ReactOS ARM64 HAL
 * LICENSE:     GPL-2.0-or-later
 * PURPOSE:     GICv2 and GICv3 interrupt delivery
 */

#include "hal.h"

#define GICD_CTLR          0x0000
#define GICD_TYPER         0x0004
#define GICD_IGROUPR       0x0080
#define GICD_ISENABLER     0x0100
#define GICD_ICENABLER     0x0180
#define GICD_ICPENDR       0x0280
#define GICD_IPRIORITYR    0x0400
#define GICD_ITARGETSR     0x0800
#define GICD_ICFGR         0x0C00
#define GICD_SGIR          0x0F00
#define GICD_IROUTER       0x6000
#define GICD_CTLR_RWP      (1UL << 31)
#define GICD_CTLR_ARE_NS   (1 << 4)
#define GICD_CTLR_ENABLE1  (1 << 1)

#define GICR_CTLR          0x0000
#define GICR_TYPER         0x0008
#define GICR_WAKER         0x0014
#define GICR_SGI_BASE      0x10000
#define GICR_CTLR_RWP      (1 << 3)
#define GICR_TYPER_LAST    (1 << 4)
#define GICR_TYPER_VLPIS   (1 << 1)
#define GICR_SLEEP         (1 << 1)
#define GICR_ASLEEP        (1 << 2)

#define GICC_CTLR          0x0000
#define GICC_PMR           0x0004
#define GICC_BPR           0x0008
#define GICC_IAR           0x000C
#define GICC_EOIR          0x0010

#define GIC_IPI            1
#define GIC_MAX_INTID      1019
#define FIRST_DEVICE_ID    32
#define FIRST_VECTOR       32
#define DEVICE_LEVEL       (CLOCK_LEVEL - 1)
#define GIC_PRIORITY(Level) ((HIGH_LEVEL - (Level)) << 4)

typedef VOID(NTAPI *PHALP_DEVICE_ROUTINE)(PKTRAP_FRAME, ULONG);

static PUCHAR HalpDistributor;
static PUCHAR HalpCpuInterface;
static ULONG HalpInterruptCount;
static ULONG64 HalpTargets[MAXIMUM_PROCESSORS];
static UCHAR HalpVectors[GIC_MAX_INTID + 1];
static USHORT HalpIds[256];
static UCHAR HalpVectorLock;

static BOOLEAN
HalpWaitClear(PUCHAR Base, ULONG Offset, ULONG Mask)
{
    ULONG64 Start = HALP_READ_SYSREG(cntvct_el0);
    ULONG64 Frequency = HALP_READ_SYSREG(cntfrq_el0);

    while (HalpRead32(Base, Offset) & Mask)
    {
        if (HALP_READ_SYSREG(cntvct_el0) - Start >= Frequency)
            return FALSE;
    }
    return TRUE;
}

static PUCHAR
HalpFindRedistributor(VOID)
{
    ULONG64 Address, Size;
    ULONG Index;
    ULONG64 Stride = HalpPlatform.RedistributorStride;
    ULONG64 Affinity = HalpAffinity();
    ULONG Aff = (ULONG)Affinity | (ULONG)(Affinity >> 32) << 24;
    ULONG64 Type, Step;
    PUCHAR Base;

    if (!HalpPlatform.RegionCount)
    {
        Address = HalpPlatform.BootRedistributor;
        for (Index = 0; Index < HalpPlatform.CpuCount; Index++)
        {
            if (HalpPlatform.Cpus[Index].Affinity == Affinity)
                Address = HalpPlatform.Cpus[Index].Redistributor;
        }
        if (!Address)
            return NULL;
        HalpRegisterMemory(Address, 0x20000);
        KeGetPcr()->HalReserved[0] = HalpMapPhysical(Address + GICR_SGI_BASE, PAGE_SIZE, TRUE);
        return KeGetPcr()->HalReserved[0] ? HalpMapPhysical(Address, PAGE_SIZE, TRUE) : NULL;
    }

    for (Index = 0; Index < HalpPlatform.RegionCount; Index++)
    {
        Address = HalpPlatform.Regions[Index].Base;
        Size = HalpPlatform.Regions[Index].Size;
        while (Size >= 0x20000)
        {
            Base = HalpMapPhysical(Address, PAGE_SIZE, TRUE);
            if (!Base)
                return NULL;
            Type = *(volatile ULONG64 *)(Base + GICR_TYPER);
            if ((Type >> 32) == Aff)
            {
                HalpRegisterMemory(Address, 0x20000);
                KeGetPcr()->HalReserved[0] = HalpMapPhysical(Address + GICR_SGI_BASE, PAGE_SIZE, TRUE);
                return KeGetPcr()->HalReserved[0] ? Base : NULL;
            }
            HalpUnmapPhysical(Base, PAGE_SIZE);
            Step = Stride ? Stride : ((Type & GICR_TYPER_VLPIS) ? 0x40000 : 0x20000);
            if ((Type & GICR_TYPER_LAST) || Step > Size || Step < 0x20000)
                break;
            Address += Step;
            Size -= Step;
        }
    }
    return NULL;
}

VOID
HalpSetPriority(KIRQL Irql)
{
    ULONG Priority = GIC_PRIORITY(Irql);

    if (HalpCpuInterface)
        HalpWrite32(HalpCpuInterface, GICC_PMR, Priority);
    else if (HalpDistributor)
        HALP_WRITE_SYSREG(icc_pmr_el1, Priority);
    __asm__ volatile("dsb sy; isb" ::: "memory");
}

BOOLEAN
HalpInitializeGic(ULONG Processor)
{
    PUCHAR Dist, Redist;
    ULONG Id, Count, Size, Value;
    BOOLEAN V3 = HalpPlatform.RegionCount || HalpPlatform.BootRedistributor;

    if (Processor == 0)
    {
        Size = V3 ? 0x10000 : 0x1000;
        Dist = HalpMapPhysical(HalpPlatform.Distributor, Size, TRUE);
        if (!Dist)
            return FALSE;
        HalpRegisterMemory(HalpPlatform.Distributor, Size);

        HalpWrite32(Dist, GICD_CTLR, 0);
        if (V3 && !HalpWaitClear(Dist, GICD_CTLR, GICD_CTLR_RWP))
            return FALSE;

        Count = ((HalpRead32(Dist, GICD_TYPER) & 31) + 1) * 32;
        HalpInterruptCount = min(Count, GIC_MAX_INTID + 1);
        for (Id = FIRST_DEVICE_ID; Id < Count; Id += 32)
        {
            HalpWrite32(Dist, GICD_ICENABLER + Id / 8, MAXULONG);
            HalpWrite32(Dist, GICD_ICPENDR + Id / 8, MAXULONG);
            if (V3)
                HalpWrite32(Dist, GICD_IGROUPR + Id / 8, MAXULONG);
        }
        if (V3)
        {
            HalpWrite32(Dist, GICD_CTLR, GICD_CTLR_ARE_NS);
            if (!HalpWaitClear(Dist, GICD_CTLR, GICD_CTLR_RWP))
                return FALSE;
            HalpWrite32(Dist, GICD_CTLR, GICD_CTLR_ARE_NS | GICD_CTLR_ENABLE1);
        }
        else
        {
            HalpCpuInterface = HalpMapPhysical(HalpPlatform.CpuInterface, 0x1000, TRUE);
            if (!HalpCpuInterface)
                return FALSE;
            HalpRegisterMemory(HalpPlatform.CpuInterface, 0x1000);
            HalpWrite32(Dist, GICD_CTLR, 1);
        }
        HalpDistributor = Dist;
    }

    HALP_WRITE_SYSREG(cntv_ctl_el0, 0);
    if (V3)
    {
        HALP_WRITE_SYSREG(icc_sre_el1, HALP_READ_SYSREG(icc_sre_el1) | 1);
        __asm__ volatile("isb");
        if (!(HALP_READ_SYSREG(icc_sre_el1) & 1))
            return FALSE;

        Redist = HalpFindRedistributor();
        if (!Redist)
            return FALSE;

        Value = HalpRead32(Redist, GICR_WAKER);
        HalpWrite32(Redist, GICR_WAKER, Value & ~GICR_SLEEP);
        if (!HalpWaitClear(Redist, GICR_WAKER, GICR_ASLEEP))
            return FALSE;

        Dist = KeGetPcr()->HalReserved[0];
        HalpWrite32(Dist, GICD_ICENABLER, MAXULONG);
        if (!HalpWaitClear(Redist, GICR_CTLR, GICR_CTLR_RWP))
            return FALSE;
        HalpWrite32(Dist, GICD_ICPENDR, MAXULONG);
        HalpWrite32(Dist, GICD_IGROUPR, MAXULONG);
        HALP_WRITE_SYSREG(icc_bpr1_el1, 0);
        HALP_WRITE_SYSREG(icc_ctlr_el1, HALP_READ_SYSREG(icc_ctlr_el1) & ~2ULL);
        HalpSetPriority(KeGetCurrentIrql());
        HALP_WRITE_SYSREG(icc_igrpen1_el1, 1);
        HalpTargets[Processor] = HalpAffinity();
    }
    else
    {
        Dist = HalpDistributor;
        HalpTargets[Processor] = HalpRead32(Dist, GICD_ITARGETSR) & 0xFF;
        KeGetPcr()->HalReserved[0] = Dist;
        HalpWrite32(HalpDistributor, GICD_ICENABLER, 0xFFFF0000);
        HalpWrite32(HalpDistributor, GICD_ICPENDR, 0xFFFF0000);
        HalpWrite32(HalpCpuInterface, GICC_BPR, 0);
        HalpSetPriority(KeGetCurrentIrql());
        HalpWrite32(HalpCpuInterface, GICC_CTLR, 1);
    }
    *(volatile UCHAR *)(Dist + GICD_IPRIORITYR + GIC_IPI) = GIC_PRIORITY(IPI_LEVEL);
    HalpWrite32(Dist, GICD_ISENABLER, 1UL << GIC_IPI);
    __asm__ volatile("dsb sy; isb" ::: "memory");
    return TRUE;
}

static VOID
HalpEnableId(ULONG Id, KIRQL Irql, BOOLEAN Edge)
{
    PUCHAR Base = Id < FIRST_DEVICE_ID ? KeGetPcr()->HalReserved[0] : HalpDistributor;
    ULONG Offset = GICD_ICFGR + (Id / 16) * 4;
    ULONG Value;
    ULONG Bit = 2UL << ((Id % 16) * 2);

    /* Several SPIs share a configuration register. */
    while (__atomic_test_and_set(&HalpVectorLock, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");
    Value = HalpRead32(Base, Offset);
    HalpWrite32(Base, Offset, Edge ? Value | Bit : Value & ~Bit);
    *(volatile UCHAR *)(Base + GICD_IPRIORITYR + Id) = GIC_PRIORITY(Irql);
    if (Id >= FIRST_DEVICE_ID)
    {
        /* KeConnectInterrupt installs the handler on the calling processor. */
        ULONG Processor = PtrToUlong(KeGetPcr()->HalReserved[2]);
        if (HalpCpuInterface)
            *(volatile UCHAR *)(Base + GICD_ITARGETSR + Id) = HalpTargets[Processor];
        else
            *(volatile ULONG64 *)(Base + GICD_IROUTER + Id * 8) = HalpTargets[Processor];
    }
    __asm__ volatile("dsb sy" ::: "memory");
    HalpWrite32(Base, GICD_ISENABLER + (Id / 32) * 4, 1UL << (Id % 32));
    __asm__ volatile("dsb sy" ::: "memory");
    __atomic_clear(&HalpVectorLock, __ATOMIC_RELEASE);
}

VOID
HalpEnableTimer(VOID)
{
    HalpEnableId(HalpPlatform.TimerId, CLOCK_LEVEL, HalpPlatform.TimerEdge);
    if (HalpPlatform.ProfileId)
    {
        HALP_WRITE_SYSREG(cntp_ctl_el0, 0);
        HalpEnableId(HalpPlatform.ProfileId, PROFILE_LEVEL, HalpPlatform.ProfileEdge);
    }
}

ULONG
NTAPI
HalGetInterruptVector(
    INTERFACE_TYPE InterfaceType,
    ULONG BusNumber,
    ULONG BusInterruptLevel,
    ULONG BusInterruptVector,
    PKIRQL Irql,
    PKAFFINITY Affinity)
{
    ULONG Id = BusInterruptVector ? BusInterruptVector : BusInterruptLevel;
    ULONG Vector;
    ULONG64 Mask;

    if (Id < FIRST_DEVICE_ID || Id >= HalpInterruptCount)
        return 0;

    Mask = HalpMaskInterrupts();
    while (__atomic_test_and_set(&HalpVectorLock, __ATOMIC_ACQUIRE))
        __asm__ volatile("yield");

    Vector = HalpVectors[Id];
    if (!Vector)
    {
        for (Vector = FIRST_VECTOR; Vector < RTL_NUMBER_OF(HalpIds); Vector++)
        {
            if (!HalpIds[Vector])
            {
                HalpIds[Vector] = Id;
                HalpVectors[Id] = Vector;
                break;
            }
        }
    }
    __atomic_clear(&HalpVectorLock, __ATOMIC_RELEASE);
    HalpRestoreInterrupts(Mask);

    if (Vector >= RTL_NUMBER_OF(HalpIds))
        return 0;
    *Irql = DEVICE_LEVEL;
    *Affinity = 1;
    return Vector;
}

BOOLEAN
NTAPI
HalEnableSystemInterrupt(ULONG Vector, KIRQL Irql, KINTERRUPT_MODE Mode)
{
    if (Vector >= RTL_NUMBER_OF(HalpIds) || !HalpIds[Vector] || Irql != DEVICE_LEVEL)
        return FALSE;
    HalpEnableId(HalpIds[Vector], Irql, Mode == Latched);
    return TRUE;
}

VOID
NTAPI
HalDisableSystemInterrupt(ULONG Vector, KIRQL Irql)
{
    ULONG Id;

    if (Vector >= RTL_NUMBER_OF(HalpIds) || !HalpIds[Vector])
        return;
    Id = HalpIds[Vector];
    HalpWrite32(HalpDistributor, GICD_ICENABLER + (Id / 32) * 4, 1UL << (Id % 32));
    if (!HalpCpuInterface && !HalpWaitClear(HalpDistributor, GICD_CTLR, GICD_CTLR_RWP))
        KeBugCheck(HAL_INITIALIZATION_FAILED);
    __asm__ volatile("dsb sy" ::: "memory");
}

VOID
NTAPI
HalArm64DispatchInterrupt(PKTRAP_FRAME TrapFrame, BOOLEAN Fiq)
{
    ULONG Token, Id, Vector;
    KIRQL OldIrql;
    PHALP_DEVICE_ROUTINE Routine;
    ULONG64 Mask = HalpMaskInterrupts();

    if (HalpCpuInterface)
        Token = HalpRead32(HalpCpuInterface, GICC_IAR);
    else if (Fiq)
        Token = HALP_READ_SYSREG(icc_iar0_el1);
    else
        Token = HALP_READ_SYSREG(icc_iar1_el1);
    Id = Token & (HalpCpuInterface ? 0x3FF : 0xFFFFFF);
    if (Id >= 1020 && Id <= 1023)
    {
        HalpRestoreInterrupts(Mask);
        return;
    }

    __asm__ volatile("dsb sy" ::: "memory");
    if (Id == GIC_IPI)
        OldIrql = KfRaiseIrql(IPI_LEVEL);
    else if (Id == HalpPlatform.TimerId)
        OldIrql = KfRaiseIrql(CLOCK_LEVEL);
    else if (Id && Id == HalpPlatform.ProfileId)
        OldIrql = KfRaiseIrql(PROFILE_LEVEL);
    else
        OldIrql = KfRaiseIrql(DEVICE_LEVEL);
    TrapFrame->PreviousIrql = OldIrql;

    if (Id == GIC_IPI)
    {
        KiIpiServiceRoutine(TrapFrame, (PKEXCEPTION_FRAME)TrapFrame - 1);
    }
    else if (Id == HalpPlatform.TimerId)
    {
        HalpClockInterrupt(TrapFrame, OldIrql);
    }
    else if (Id && Id == HalpPlatform.ProfileId)
    {
        HalpProfileInterrupt(TrapFrame);
    }
    else if (Id >= FIRST_DEVICE_ID && Id < HalpInterruptCount)
    {
        Vector = HalpVectors[Id];
        Routine = ((PKIPCR)KeGetPcr())->Idt[Vector];
        if (Vector && Routine)
        {
            __asm__ volatile("msr daifclr, #2" ::: "memory");
            Routine(TrapFrame, Vector);
            HalpMaskInterrupts();
        }
        else
        {
            HalpWrite32(HalpDistributor, GICD_ICENABLER + (Id / 32) * 4, 1UL << (Id % 32));
        }
    }

    __asm__ volatile("dsb sy" ::: "memory");
    if (HalpCpuInterface)
        HalpWrite32(HalpCpuInterface, GICC_EOIR, Token);
    else if (Fiq)
        HALP_WRITE_SYSREG(icc_eoir0_el1, Token);
    else
        HALP_WRITE_SYSREG(icc_eoir1_el1, Token);
    __asm__ volatile("isb" ::: "memory");
    KfLowerIrql(OldIrql);
    HalpRestoreInterrupts(Mask);
}

VOID
NTAPI
HalRequestIpi(KAFFINITY TargetSet)
{
    ULONG Processor;
    ULONG64 Affinity, Request;
    ULONG Targets = 0;

    /* Publish the packet before any target can observe the SGI. */
    __asm__ volatile("dsb ishst" ::: "memory");
    for (Processor = 0; TargetSet; Processor++, TargetSet >>= 1)
    {
        if (!(TargetSet & 1))
            continue;
        if (HalpCpuInterface)
        {
            Targets |= HalpTargets[Processor];
            continue;
        }

        Affinity = HalpTargets[Processor];
        Request = ((Affinity & 0xFF00000000ULL) << 16) | ((Affinity & 0xF0) << 40) | ((Affinity & 0xFF0000) << 16) |
                  (GIC_IPI << 24) | ((Affinity & 0xFF00) << 8) | (1UL << (Affinity & 15));
        HALP_WRITE_SYSREG(icc_sgi1r_el1, Request);
    }
    if (Targets)
        HalpWrite32(HalpDistributor, GICD_SGIR, (Targets << 16) | GIC_IPI);
    __asm__ volatile("dsb ish; isb" ::: "memory");
}
