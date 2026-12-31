/* One lock for the bus to the power chips (SPMI arbiter), shared by all our drivers that use it.
 * The arbiter takes one command at a time from us, whatever channel it is on; a second one meanwhile is dropped (status bit 3). Android's
 * spmi-pmic-arb.c holds one lock around every command for that reason. Counted on the phone 2026-12-24 (f6dev\bus_try.ps1): about 200 dropped
 * reads in 5 s while the button driver looked every 20 ms, 0 - 6 without it.
 * Take it around one command: start, wait, fetch. PASSIVE_LEVEL only. The ADSP has its own entry to the bus and does not matter here. */
#pragma once
#include <ntddk.h>

NTSYSAPI NTSTATUS NTAPI ZwCreateEvent(PHANDLE h, ACCESS_MASK access, POBJECT_ATTRIBUTES oa, EVENT_TYPE type, BOOLEAN state); /* ntifs.h only */

typedef struct { HANDLE name; PKEVENT ev; } pmic_bus_t;

static NTSTATUS pmic_bus_open(_Out_ pmic_bus_t* b)
{
    UNICODE_STRING n = RTL_CONSTANT_STRING(L"\\KernelObjects\\F6PmicBus");
    OBJECT_ATTRIBUTES oa;
    NTSTATUS st;
    b->ev = NULL;
    InitializeObjectAttributes(&oa, &n, OBJ_KERNEL_HANDLE | OBJ_OPENIF | OBJ_CASE_INSENSITIVE, NULL, NULL);
    st = ZwCreateEvent(&b->name, EVENT_ALL_ACCESS, &oa, SynchronizationEvent, TRUE); /* made free by the first one, the others open it */
    if (!NT_SUCCESS(st)) { b->name = NULL; return st; }
    st = ObReferenceObjectByHandle(b->name, EVENT_ALL_ACCESS, *ExEventObjectType, KernelMode, (PVOID*)&b->ev, NULL);
    if (!NT_SUCCESS(st)) { ZwClose(b->name); b->name = NULL; b->ev = NULL; }
    return st;
}

static VOID pmic_bus_close(_Inout_ pmic_bus_t* b)
{
    if (b->ev) ObDereferenceObject(b->ev);
    if (b->name) ZwClose(b->name); /* the name lives as long as someone has it open */
    b->ev = NULL;
    b->name = NULL;
}

/* a command takes some 10 us; whoever waits longer than this gives up instead of hanging */
static BOOLEAN pmic_bus_take(_In_ const pmic_bus_t* b)
{
    LARGE_INTEGER t;
    t.QuadPart = -100 * 10000LL;
    return KeWaitForSingleObject(b->ev, Executive, KernelMode, FALSE, &t) == STATUS_SUCCESS;
}

static VOID pmic_bus_give(_In_ const pmic_bus_t* b) { KeSetEvent(b->ev, IO_NO_INCREMENT, FALSE); }
