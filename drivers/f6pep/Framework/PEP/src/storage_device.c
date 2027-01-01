/* Poco F6: storage has to be asleep before the whole chip sleeps.
 * Microsoft's storufs.sys puts the link to the flash chip to sleep 50 ms after the last work (idle state F1), with an ordinary timer. In the deepest
 * level Windows stops such timers. When the phone got there within those 50 ms, the link stayed awake for the whole sleep (144 s seen) and with it the
 * chip. Windows asks the power driver of a device which state the device needs before each shared level (PEP_DPM_COMPONENT_IDLE_CONSTRAINTS) and then
 * waits for it, but only if that driver has taken the device. So storage is taken here, for this one answer: its clocks, supplies and speed stay with the
 * boot firmware and, in whole-chip sleep, with chip_gate (hw_win.c). Nothing of this touches hardware.
 * Only with firmware that offers the whole-chip levels (name Chip.F1 in its tables). Parameters\StorageFirst = 0 switches it off (next start). */
#include "storage_device.h"
#include <pepfx.h>
#include "trace.h"
#include "storage_device.tmh"

#define STORAGE_ACPI_TABLES 76u /* SystemFirmwareTableInformation */
#define STORAGE_LEVELS 3u       /* the firmware's shared levels: l3-off, cx-ret, llcc-off; the last two need the supply of storage's controller */
NTSYSAPI NTSTATUS NTAPI ZwQuerySystemInformation(ULONG, PVOID, ULONG, PULONG);

typedef struct {
    ULONG provider, action, table, bytes;
    UCHAR data[1];
} storage_table_t;

enum { D_ASKED, D_FIRMWARE, D_ACCEPTED, D_COMPONENTS, D_STATES, D_LEVELS, D_ANSWERED, D_DSTATE, D_CNT };
static volatile LONG diag[D_CNT];
static volatile LONG prepared, registered;
static volatile LONG idle_state;

static BOOLEAN chip_levels_offered(VOID)
{
    static const char name[] = "Chip.F1";
    storage_table_t* t;
    ULONG size = 0x10000u, got = 0u, i;
    BOOLEAN found = FALSE;
    t = ExAllocatePool2(POOL_FLAG_NON_PAGED, size, POOL_TAG);
    if (!t)
        return FALSE;
    t->provider = 0x41435049u; /* ACPI */
    t->action = 1u;            /* get */
    t->table = 0x54445353u;    /* SSDT, the first one is ours */
    t->bytes = size - FIELD_OFFSET(storage_table_t, data);
    if (NT_SUCCESS(ZwQuerySystemInformation(STORAGE_ACPI_TABLES, t, size, &got)) && t->bytes <= size - FIELD_OFFSET(storage_table_t, data))
        for (i = 0u; !found && i + sizeof(name) - 1u <= t->bytes; ++i)
            found = RtlEqualMemory(t->data + i, name, sizeof(name) - 1u);
    ExFreePool(t);
    return found;
}

static BOOLEAN is_storage(PCUNICODE_STRING id)
{
    static const UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\_SB.UFS0");
    return id && id->Buffer && !(id->Length & 1u) && id->Length <= id->MaximumLength && RtlEqualUnicodeString(id, &path, TRUE);
}

ULONG storage_device_state(VOID)
{
    return InterlockedCompareExchange(&registered, 0, 0) ? (ULONG)InterlockedCompareExchange(&idle_state, 0, 0) : MAXULONG;
}

BOOLEAN storage_device_notify(ULONG notify, PVOID data, BOOLEAN* result)
{
    ULONG i;
    if (!data || !result)
        return FALSE;
    switch (notify) {
        case PEP_DPM_PREPARE_DEVICE: {
            PPEP_PREPARE_DEVICE r = data;
            if (KeGetCurrentIrql() != PASSIVE_LEVEL || !is_storage(r->DeviceId))
                return FALSE;
            InterlockedIncrement(&diag[D_ASKED]);
            if (!registry_query_u_long(L"StorageFirst", 1u) || !chip_levels_offered())
                return FALSE; /* as before: nobody takes it */
            InterlockedExchange(&diag[D_FIRMWARE], 1);
            InterlockedExchange(&prepared, 1);
            r->DeviceAccepted = TRUE;
            *result = TRUE;
            return TRUE;
        }
        case PEP_DPM_ABANDON_DEVICE: {
            PPEP_ABANDON_DEVICE r = data;
            if (KeGetCurrentIrql() != PASSIVE_LEVEL || !is_storage(r->DeviceId) || !InterlockedExchange(&prepared, 0))
                return FALSE;
            r->DeviceAccepted = TRUE;
            *result = TRUE;
            return TRUE;
        }
        case PEP_DPM_REGISTER_DEVICE: {
            PPEP_REGISTER_DEVICE r = data;
            if (KeGetCurrentIrql() != PASSIVE_LEVEL || !is_storage(r->DeviceId) || !InterlockedCompareExchange(&prepared, 0, 0))
                return FALSE;
            r->DeviceAccepted = PepDeviceNotAccepted;
            r->DeviceHandle = NULL;
            *result = TRUE;
            if (!r->Register)
                return TRUE;
            InterlockedExchange(&diag[D_COMPONENTS], (LONG)r->Register->ComponentCount);
            if (r->Register->ComponentCount != 1u || !r->Register->Components[0])
                return TRUE;
            InterlockedExchange(&diag[D_STATES], (LONG)r->Register->Components[0]->IdleStateCount);
            if (r->Register->Components[0]->IdleStateCount < 2u) /* no sleeping link, nothing to wait for */
                return TRUE;
            InterlockedExchange(&idle_state, 0);
            InterlockedExchange(&registered, 1);
            InterlockedExchange(&diag[D_ACCEPTED], 1);
            r->DeviceHandle = (PEPHANDLE)&registered;
            r->DeviceAccepted = PepDeviceAccepted;
            return TRUE;
        }
        case PEP_DPM_UNREGISTER_DEVICE:
        case PEP_DPM_DEVICE_POWER_STATE:
        case PEP_DPM_POWER_CONTROL_REQUEST:
        case PEP_DPM_POWER_CONTROL_COMPLETE:
        case PEP_DPM_DEVICE_STARTED:
        case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE:
        case PEP_DPM_DEVICE_IDLE_CONSTRAINTS:
        case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS:
        case PEP_DPM_QUERY_COMPONENT_PERF_CAPABILTIES:
        case PEP_DPM_QUERY_COMPONENT_PERF_SET:
        case PEP_DPM_QUERY_COMPONENT_PERF_SET_NAME:
        case PEP_DPM_QUERY_COMPONENT_PERF_STATES:
        case PEP_DPM_REGISTER_COMPONENT_PERF_STATES:
        case PEP_DPM_REQUEST_COMPONENT_PERF_STATE:
        case PEP_DPM_QUERY_CURRENT_COMPONENT_PERF_STATE:
            if (*(PVOID*)data != (PVOID)&registered) /* all of them start with the handle */
                return FALSE;
            break;
        case PEP_DPM_REGISTER_CRASHDUMP_DEVICE:
            if (((PPEP_REGISTER_CRASHDUMP_DEVICE)data)->DeviceHandle != (PEPHANDLE)&registered)
                return FALSE;
            break;
        default:
            return FALSE;
    }
    *result = FALSE; /* what is not named below is "not offered", as without a power driver */
    switch (notify) {
        case PEP_DPM_UNREGISTER_DEVICE:
            InterlockedExchange(&registered, 0);
            *result = TRUE;
            break;
        case PEP_DPM_DEVICE_POWER_STATE:
            InterlockedExchange(&diag[D_DSTATE], (LONG)((PPEP_DEVICE_POWER_STATE)data)->PowerState);
            *result = TRUE;
            break;
        case PEP_DPM_DEVICE_STARTED:
            *result = TRUE;
            break;
        case PEP_DPM_NOTIFY_COMPONENT_IDLE_STATE: {
            PPEP_NOTIFY_COMPONENT_IDLE_STATE r = data;
            /* told twice, before and after storufs acts: awake counts from the first, asleep from the second */
            if (!r->IdleState || r->DriverNotified)
                InterlockedExchange(&idle_state, (LONG)r->IdleState);
            r->Completed = TRUE;
            *result = TRUE;
            break;
        }
        case PEP_DPM_COMPONENT_IDLE_CONSTRAINTS: {
            PPEP_COMPONENT_PLATFORM_CONSTRAINTS r = data;
            InterlockedExchange(&diag[D_LEVELS], (LONG)r->PlatformStateCount);
            if (r->Component || !r->MinimumFStates || r->PlatformStateCount != STORAGE_LEVELS)
                break;
            for (i = 0u; i < STORAGE_LEVELS; ++i)
                r->MinimumFStates[i] = i ? 1u : 0u;
            InterlockedIncrement(&diag[D_ANSWERED]);
            *result = TRUE;
            break;
        }
        default:
            break;
    }
    return TRUE;
}

VOID storage_device_save(VOID)
{
    static const WCHAR path[] = L"\\Registry\\Machine\\System\\CurrentControlSet\\Services\\qcpep_8480\\Parameters";
    static LONG saved[D_CNT] = {-1};
    LONG now[D_CNT];
    UNICODE_STRING key, name;
    OBJECT_ATTRIBUTES oa;
    HANDLE h = NULL;
    ULONG i;
    for (i = 0u; i < D_CNT; ++i)
        now[i] = InterlockedCompareExchange(&diag[i], 0, 0);
    now[D_DSTATE] = saved[D_DSTATE]; /* changes with every pause: saved only together with something else */
    if (RtlEqualMemory(now, saved, sizeof(now)))
        return;
    now[D_DSTATE] = InterlockedCompareExchange(&diag[D_DSTATE], 0, 0);
    RtlCopyMemory(saved, now, sizeof(saved));
    TraceEvents(TRACE_LEVEL_WARNING, TRACE_POWER, "storage: asked %ld firmware %ld taken %ld components %ld states %ld levels %ld answered %ld power %ld",
                now[D_ASKED], now[D_FIRMWARE], now[D_ACCEPTED], now[D_COMPONENTS], now[D_STATES], now[D_LEVELS], now[D_ANSWERED], now[D_DSTATE]);
    RtlInitUnicodeString(&key, path);
    RtlInitUnicodeString(&name, L"StorageDiag");
    InitializeObjectAttributes(&oa, &key, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwOpenKey(&h, KEY_SET_VALUE, &oa))) {
        (VOID) ZwSetValueKey(h, &name, 0u, REG_BINARY, now, sizeof(now));
        ZwClose(h);
    }
}
