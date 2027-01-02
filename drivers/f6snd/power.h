/* f6snd - the microphone chip's supply. Our table goes to the power driver (f6pep) before Windows' sound framework registers this device for power, as
 * Qualcomm's own drivers do it; from then on the supply follows the device: on in D0, off in D3. Included by f6snd.cpp. */
#include "power_table.h"
/* {A0E1DD36-DFB9-4C0E-BBAA-78F0746BE181}: the power driver takes tables here (drivers\f6pep\api\resource_ddi.h) */
static const GUID PEP_TABLES = { 0xa0e1dd36, 0xdfb9, 0x4c0e, { 0xbb, 0xaa, 0x78, 0xf0, 0x74, 0x6b, 0xe1, 0x81 } };
typedef struct { INTERFACE i; NTSTATUS (*take)(PVOID table, PVOID unused); } pep_tables_t;

static NTSTATUS pep_ask(PDEVICE_OBJECT top, pep_tables_t* t)
{
    KEVENT done;
    IO_STATUS_BLOCK io;
    PIO_STACK_LOCATION s;
    PIRP irp;
    NTSTATUS st;
    KeInitializeEvent(&done, NotificationEvent, FALSE);
    irp = IoBuildSynchronousFsdRequest(IRP_MJ_PNP, top, NULL, 0, NULL, &done, &io);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    irp->IoStatus.Status = STATUS_NOT_SUPPORTED;
    s = IoGetNextIrpStackLocation(irp);
    s->MinorFunction = IRP_MN_QUERY_INTERFACE;
    s->Parameters.QueryInterface.InterfaceType = &PEP_TABLES;
    s->Parameters.QueryInterface.Size = sizeof(*t);
    s->Parameters.QueryInterface.Version = 1;
    s->Parameters.QueryInterface.Interface = &t->i;
    st = IoCallDriver(top, irp);
    if (st == STATUS_PENDING) { KeWaitForSingleObject(&done, Executive, KernelMode, FALSE, NULL); st = io.Status; }
    return st;
}
/* never stops the sound: without the table only the microphones depend on Bluetooth */
static VOID power_hand_in(VOID)
{
    pep_tables_t t;
    PZZWSTR all = NULL;
    UNICODE_STRING name;
    PFILE_OBJECT file = NULL;
    PDEVICE_OBJECT dev = NULL, top;
    PVOID copy;
    NTSTATUS st = IoGetDeviceInterfaces(&PEP_TABLES, NULL, 0, &all);
    if (NT_SUCCESS(st)) {
        if (*all) { RtlInitUnicodeString(&name, all); st = IoGetDeviceObjectPointer(&name, FILE_READ_DATA, &file, &dev); } else st = STATUS_NOT_FOUND;
        ExFreePool(all);
    }
    if (!NT_SUCCESS(st)) { say("power driver not found: %08X", st); return; }
    RtlZeroMemory(&t, sizeof(t));
    top = IoGetAttachedDeviceReference(dev);
    st = pep_ask(top, &t);
    ObDereferenceObject(top);
    if (NT_SUCCESS(st) && !t.take) st = STATUS_NOT_SUPPORTED;
    if (NT_SUCCESS(st)) {
        copy = ExAllocatePool2(POOL_FLAG_NON_PAGED, POWER_TABLE_BYTES, TAG);
        if (copy) { RtlCopyMemory(copy, power_table, POWER_TABLE_BYTES); st = t.take(copy, NULL); ExFreePoolWithTag(copy, TAG); } else st = STATUS_INSUFFICIENT_RESOURCES;
        if (t.i.InterfaceDereference) t.i.InterfaceDereference(t.i.Context);
    }
    ObDereferenceObject(file);
    say("the microphones' supply: table %s %08X", NT_SUCCESS(st) ? "taken" : "NOT taken", st);
}