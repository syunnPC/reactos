#include "precomp.h"
#include <reactos/drivers/pci/acpiroute.h>

#define NDEBUG
#include <debug.h>

VOID
NTAPI
AcpiInterfaceReference(PVOID Context)
{
  UNIMPLEMENTED;
}

VOID
NTAPI
AcpiInterfaceDereference(PVOID Context)
{
  UNIMPLEMENTED;
}

NTSTATUS
NTAPI
AcpiInterfaceConnectVector(PDEVICE_OBJECT Context,
                           ULONG GpeNumber,
                           KINTERRUPT_MODE Mode,
                           BOOLEAN Shareable,
                           PGPE_SERVICE_ROUTINE ServiceRoutine,
                           PVOID ServiceContext,
                           PVOID ObjectContext)
{
  UNIMPLEMENTED;

  return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
AcpiInterfaceDisconnectVector(PVOID ObjectContext)
{
  UNIMPLEMENTED;

  return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
AcpiInterfaceEnableEvent(PDEVICE_OBJECT Context,
                         PVOID ObjectContext)
{
  UNIMPLEMENTED;

  return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
AcpiInterfaceDisableEvent(PDEVICE_OBJECT Context,
                          PVOID ObjectContext)
{
  UNIMPLEMENTED;

  return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
AcpiInterfaceClearStatus(PDEVICE_OBJECT Context,
                         PVOID ObjectContext)
{
  UNIMPLEMENTED;

  return STATUS_NOT_IMPLEMENTED;
}

NTSTATUS
NTAPI
AcpiInterfaceNotificationsRegister(PDEVICE_OBJECT Context,
                                   PDEVICE_NOTIFY_CALLBACK NotificationHandler,
                                   PVOID NotificationContext)
{
  UNIMPLEMENTED;

  return STATUS_SUCCESS;
}

VOID
NTAPI
AcpiInterfaceNotificationsUnregister(PDEVICE_OBJECT Context,
                                     PDEVICE_NOTIFY_CALLBACK NotificationHandler)
{
  UNIMPLEMENTED;
}

static VOID NTAPI
AcpiRoutingReference(PVOID Context)
{
    PPDO_DEVICE_DATA Device = Context;
    ObReferenceObject(Device->Common.Self);
}

static VOID NTAPI
AcpiRoutingDereference(PVOID Context)
{
    PPDO_DEVICE_DATA Device = Context;
    ObDereferenceObject(Device->Common.Self);
}

static ACPI_RESOURCE *
AcpiLinkResource(ACPI_RESOURCE *Resource, ULONG Index)
{
    while (Resource->Type != ACPI_RESOURCE_TYPE_END_TAG)
    {
        if (!Index--)
            return Resource;
        Resource = ACPI_NEXT_RESOURCE(Resource);
    }
    return NULL;
}

static ULONG
AcpiLinkInterrupt(ACPI_RESOURCE *Resource, ULONG Index)
{
    if (Resource && Resource->Type == ACPI_RESOURCE_TYPE_IRQ &&
        Index < Resource->Data.Irq.InterruptCount)
        return Resource->Data.Irq.Interrupts[Index];

    if (Resource && Resource->Type == ACPI_RESOURCE_TYPE_EXTENDED_IRQ &&
        Index < Resource->Data.ExtendedIrq.InterruptCount)
        return Resource->Data.ExtendedIrq.Interrupts[Index];

    return MAXULONG;
}

static ULONG
AcpiReadLink(ACPI_HANDLE Link, ULONG Index)
{
    ACPI_BUFFER Buffer = {ACPI_ALLOCATE_BUFFER, NULL};
    ULONGLONG State;
    ULONG Interrupt;

    if (ACPI_SUCCESS(acpi_evaluate_integer(Link, "_STA", NULL, &State)) && !(State & 2))
        return MAXULONG;

    if (ACPI_FAILURE(AcpiGetCurrentResources(Link, &Buffer)))
        return MAXULONG;

    Interrupt = AcpiLinkInterrupt(AcpiLinkResource(Buffer.Pointer, Index), 0);
    AcpiOsFree(Buffer.Pointer);
    return Interrupt ? Interrupt : MAXULONG;
}

static ULONG
AcpiRouteLink(ACPI_HANDLE Link, ULONG Index, UCHAR Line)
{
    ACPI_BUFFER Buffer = {ACPI_ALLOCATE_BUFFER, NULL};
    ACPI_RESOURCE *Resource;
    ULONG Interrupt, Candidate, i;

    Interrupt = AcpiReadLink(Link, Index);
    if (Interrupt != MAXULONG || ACPI_FAILURE(AcpiGetPossibleResources(Link, &Buffer)))
        return Interrupt;

    /* A disabled link has no usable _CRS. Prefer the firmware's line if it
     * is among the choices for this link, then verify the assignment. */
    Resource = AcpiLinkResource(Buffer.Pointer, Index);
    for (i = 0; (Candidate = AcpiLinkInterrupt(Resource, i)) != MAXULONG; i++)
    {
        if (Candidate && (Interrupt == MAXULONG || Candidate == Line))
            Interrupt = Candidate;
    }

    if (Interrupt != MAXULONG)
    {
        if (Resource->Type == ACPI_RESOURCE_TYPE_IRQ)
        {
            Resource->Data.Irq.InterruptCount = 1;
            Resource->Data.Irq.Interrupts[0] = (UCHAR)Interrupt;
        }
        else
        {
            Resource->Data.ExtendedIrq.InterruptCount = 1;
            Resource->Data.ExtendedIrq.Interrupts[0] = Interrupt;
        }

        if (ACPI_SUCCESS(AcpiSetCurrentResources(Link, &Buffer)))
            Interrupt = AcpiReadLink(Link, Index);
        else
            Interrupt = MAXULONG;
    }
    AcpiOsFree(Buffer.Pointer);
    return Interrupt;
}

static ACPI_HANDLE
AcpiFindBridge(ACPI_HANDLE Parent, PCI_SLOT_NUMBER Slot)
{
    ACPI_HANDLE Child = NULL;
    ULONGLONG Address;

    while (ACPI_SUCCESS(AcpiGetNextObject(ACPI_TYPE_DEVICE, Parent, Child, &Child)))
    {
        if (ACPI_SUCCESS(acpi_evaluate_integer(Child, "_ADR", NULL, &Address)) &&
            (Address >> 16) == Slot.u.bits.DeviceNumber &&
            ((USHORT)Address == Slot.u.bits.FunctionNumber || (USHORT)Address == 0xFFFF))
            return Child;
    }
    return NULL;
}

static NTSTATUS NTAPI
AcpiGetPciInterrupt(
    PVOID Context,
    PCI_SLOT_NUMBER *Path,
    ULONG Count,
    UCHAR Pin,
    UCHAR Line,
    PULONG Interrupt)
{
    PPDO_DEVICE_DATA Device = Context;
    ACPI_HANDLE Bus, Link;
    ACPI_BUFFER Buffer;
    ACPI_PCI_ROUTING_TABLE *Entry;
    ULONG i, j, Gsi;

    /* Path[0] is the endpoint. Try the nearest bridge's _PRT first,
     * swizzling the pin once for each bridge that does not route it. */
    Pin--;
    for (i = 0; i < Count; i++)
    {
        Bus = Device->AcpiHandle;
        for (j = Count - 1; Bus && j > i; j--)
            Bus = AcpiFindBridge(Bus, Path[j]);

        Buffer.Length = ACPI_ALLOCATE_BUFFER;
        Buffer.Pointer = NULL;
        if (Bus && ACPI_SUCCESS(AcpiGetIrqRoutingTable(Bus, &Buffer)))
        {
            for (Entry = Buffer.Pointer; Entry->Length;
                 Entry = (ACPI_PCI_ROUTING_TABLE *)((PUCHAR)Entry + Entry->Length))
            {
                if ((Entry->Address >> 16) != Path[i].u.bits.DeviceNumber ||
                    ((USHORT)Entry->Address != 0xFFFF &&
                     (USHORT)Entry->Address != Path[i].u.bits.FunctionNumber) ||
                    Entry->Pin != Pin)
                    continue;

                Gsi = Entry->SourceIndex;
                if (Entry->Source[0])
                {
                    if (ACPI_SUCCESS(AcpiGetHandle(Bus, Entry->Source, &Link)))
                        Gsi = AcpiRouteLink(Link, Entry->SourceIndex, Line);
                    else
                        Gsi = MAXULONG;
                }
                AcpiOsFree(Buffer.Pointer);
                if (Gsi == MAXULONG)
                    return STATUS_NOT_FOUND;
                *Interrupt = Gsi;
                return STATUS_SUCCESS;
            }
            AcpiOsFree(Buffer.Pointer);
        }
        Pin = (Pin + Path[i].u.bits.DeviceNumber) & 3;
    }
    return STATUS_NOT_FOUND;
}

NTSTATUS
Bus_PDO_QueryInterface(PPDO_DEVICE_DATA DeviceData,
                       PIRP Irp)
{
  PIO_STACK_LOCATION IrpSp = IoGetCurrentIrpStackLocation(Irp);
  PACPI_INTERFACE_STANDARD AcpiInterface;

  if (IsEqualGUID(IrpSp->Parameters.QueryInterface.InterfaceType, &GUID_TRANSLATOR_INTERFACE_STANDARD))
      return STATUS_NOT_SUPPORTED;

  if (IrpSp->Parameters.QueryInterface.Version != 1)
  {
      DPRINT1("Invalid version number: %d\n",
              IrpSp->Parameters.QueryInterface.Version);
      return STATUS_INVALID_PARAMETER;
  }

  if (IsEqualGUID(IrpSp->Parameters.QueryInterface.InterfaceType, &GUID_ACPI_PCI_ROUTING_INTERFACE))
  {
      PACPI_PCI_ROUTING_INTERFACE Routing;

      if (IrpSp->Parameters.QueryInterface.Size < sizeof(*Routing))
          return STATUS_BUFFER_TOO_SMALL;

      Routing = (PACPI_PCI_ROUTING_INTERFACE)IrpSp->Parameters.QueryInterface.Interface;
      Routing->Interface.Size = sizeof(*Routing);
      Routing->Interface.Version = 1;
      Routing->Interface.Context = DeviceData;
      Routing->Interface.InterfaceReference = AcpiRoutingReference;
      Routing->Interface.InterfaceDereference = AcpiRoutingDereference;
      Routing->GetInterrupt = AcpiGetPciInterrupt;
      AcpiRoutingReference(DeviceData);
      return STATUS_SUCCESS;
  }

  if (RtlCompareMemory(IrpSp->Parameters.QueryInterface.InterfaceType,
                        &GUID_ACPI_INTERFACE_STANDARD, sizeof(GUID)) == sizeof(GUID))
  {
      DPRINT("GUID_ACPI_INTERFACE_STANDARD\n");

      if (IrpSp->Parameters.QueryInterface.Size < sizeof(ACPI_INTERFACE_STANDARD))
      {
          DPRINT1("Buffer too small! (%d)\n", IrpSp->Parameters.QueryInterface.Size);
          return STATUS_BUFFER_TOO_SMALL;
      }

     AcpiInterface = (PACPI_INTERFACE_STANDARD)IrpSp->Parameters.QueryInterface.Interface;

     AcpiInterface->InterfaceReference = AcpiInterfaceReference;
     AcpiInterface->InterfaceDereference = AcpiInterfaceDereference;
     AcpiInterface->GpeConnectVector = AcpiInterfaceConnectVector;
     AcpiInterface->GpeDisconnectVector = AcpiInterfaceDisconnectVector;
     AcpiInterface->GpeEnableEvent = AcpiInterfaceEnableEvent;
     AcpiInterface->GpeDisableEvent = AcpiInterfaceDisableEvent;
     AcpiInterface->GpeClearStatus = AcpiInterfaceClearStatus;
     AcpiInterface->RegisterForDeviceNotifications = AcpiInterfaceNotificationsRegister;
     AcpiInterface->UnregisterForDeviceNotifications = AcpiInterfaceNotificationsUnregister;

     return STATUS_SUCCESS;
  }
  else
  {
      DPRINT1("Invalid GUID\n");
      return STATUS_NOT_SUPPORTED;
  }
}
