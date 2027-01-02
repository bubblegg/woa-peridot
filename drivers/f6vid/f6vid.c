/* f6vid: driver of the video unit (Qualcomm Iris 3, vpu 3.3) of the Poco F6, ACPI\F6WA000D (\_SB.VID0). Own driver because Qualcomm's Windows engine speaks another
 * command set than the phone's own firmware. Log: C:\f6dev\logs\f6vid.log */
#include "f6vid.h"
#include <wdmsec.h>
#include <initguid.h>

static const GUID F6VID = F6VID_GUID;
dev_t* g_dev;

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD evt_add;
EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release;
EVT_WDF_DEVICE_D0_ENTRY evt_d0_entry;
EVT_WDF_DEVICE_D0_EXIT evt_d0_exit;
EVT_WDF_DEVICE_FILE_CREATE evt_create;
EVT_WDF_FILE_CLEANUP evt_file_cleanup;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL evt_ioctl;
EVT_WDF_TIMER evt_rest;
EVT_WDF_IO_TARGET_QUERY_REMOVE evt_query_remove;

VOID say(PCSTR fmt, ...)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6vid.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR line[260];
    LARGE_INTEGER now;
    TIME_FIELDS tf;
    size_t n = 0;
    va_list ap;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeQuerySystemTime(&now);
    ExSystemTimeToLocalTime(&now, &now);
    RtlTimeToTimeFields(&now, &tf);
    (VOID)RtlStringCbPrintfA(line, sizeof(line), "%02d:%02d:%02d.%03d ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
    (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
    va_start(ap, fmt);
    (VOID)RtlStringCbVPrintfA(line + n, sizeof(line) - n - 2, fmt, ap);
    va_end(ap);
    (VOID)RtlStringCbCatA(line, sizeof(line), "\r\n");
    InitializeObjectAttributes(&oa, &path, OBJ_KERNEL_HANDLE | OBJ_CASE_INSENSITIVE, NULL, NULL);
    if (NT_SUCCESS(ZwCreateFile(&h, FILE_APPEND_DATA | SYNCHRONIZE, &oa, &io, NULL, FILE_ATTRIBUTE_NORMAL, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                FILE_OPEN_IF, FILE_SYNCHRONOUS_IO_NONALERT | FILE_NON_DIRECTORY_FILE | FILE_WRITE_THROUGH, NULL, 0))) {
        (VOID)RtlStringCbLengthA(line, sizeof(line), &n);
        (VOID)ZwWriteFile(h, NULL, NULL, NULL, &io, line, (ULONG)n, NULL, NULL);
        ZwClose(h);
    }
}

_Use_decl_annotations_
NTSTATUS evt_query_remove(WDFIOTARGET t)
{
    UNREFERENCED_PARAMETER(t);
    return STATUS_DEVICE_BUSY; /* the drivers below us stay as long as we run */
}

/* the other drivers' interfaces, opened once; part = text the name must contain */
NTSTATUS open_interface(dev_t* d, const GUID* g, PCWSTR part, WDFIOTARGET* t)
{
    PZZWSTR all = NULL;
    PWSTR p;
    WDF_IO_TARGET_OPEN_PARAMS o;
    WDF_OBJECT_ATTRIBUTES a;
    UNICODE_STRING name;
    WDFIOTARGET n;
    NTSTATUS st;
    if (*t) return STATUS_SUCCESS;
    st = IoGetDeviceInterfaces(g, NULL, 0, &all);
    if (!NT_SUCCESS(st)) return st;
    for (p = all; *p; p += wcslen(p) + 1) {
        size_t i, k, m = part ? wcslen(part) : 0;
        if (!part) break;
        for (i = 0; p[i]; ++i) { for (k = 0; k < m && RtlUpcaseUnicodeChar(p[i + k]) == part[k]; ++k) ; if (k == m) break; }
        if (p[i]) break;
    }
    st = STATUS_OBJECT_NAME_NOT_FOUND;
    if (*p) {
        RtlInitUnicodeString(&name, p);
        WDF_OBJECT_ATTRIBUTES_INIT(&a);
        a.ParentObject = d->dev;
        st = WdfIoTargetCreate(d->dev, &a, &n);
        if (NT_SUCCESS(st)) {
            WDF_IO_TARGET_OPEN_PARAMS_INIT_OPEN_BY_NAME(&o, &name, GENERIC_READ | GENERIC_WRITE);
            o.ShareAccess = FILE_SHARE_READ | FILE_SHARE_WRITE;
            o.EvtIoTargetQueryRemove = evt_query_remove;
            st = WdfIoTargetOpen(n, &o);
            if (NT_SUCCESS(st)) *t = n; else WdfObjectDelete(n);
        }
    }
    ExFreePool(all);
    return st;
}

/* in the ending program itself, before Windows takes its memory apart */
static VOID process_note(HANDLE parent, HANDLE pid, BOOLEAN create)
{
    UNREFERENCED_PARAMETER(parent);
    if (!create) session_process_end(g_dev, pid);
}

_Use_decl_annotations_
NTSTATUS evt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST res)
{
    dev_t* d = get_dev(dev);
    ULONG i;
    UNREFERENCED_PARAMETER(raw);
    for (i = 0; i < WdfCmResourceListGetCount(res); ++i) {
        PCM_PARTIAL_RESOURCE_DESCRIPTOR r = WdfCmResourceListGetDescriptor(res, i);
        if (r->Type != CmResourceTypeMemory || d->reg) continue;
        if (r->u.Memory.Length < 0xF0000) return STATUS_DEVICE_CONFIGURATION_ERROR;
        d->reg_size = r->u.Memory.Length;
        d->reg = MmMapIoSpaceEx(r->u.Memory.Start, d->reg_size, PAGE_READWRITE | PAGE_NOCACHE);
    }
    if (!d->reg) return STATUS_DEVICE_CONFIGURATION_ERROR;
    if (!d->told_ends) {
        NTSTATUS st = PsSetCreateProcessNotifyRoutine(process_note, FALSE);
        if (NT_SUCCESS(st)) d->told_ends = TRUE; else say("no news about ending programs: %08X", st);
    }
    return power_register(d);
}

_Use_decl_annotations_
NTSTATUS evt_release(WDFDEVICE dev, WDFCMRESLIST res)
{
    dev_t* d = get_dev(dev);
    UNREFERENCED_PARAMETER(res);
    if (d->told_ends) { (VOID)PsSetCreateProcessNotifyRoutine(process_note, TRUE); d->told_ends = FALSE; } /* waits for one that runs */
    (VOID)WdfTimerStop(d->rest, TRUE);
    core_sleep(d);
    mem_stop(d);
    power_unregister(d);
    if (d->reg) { MmUnmapIoSpace((PVOID)d->reg, d->reg_size); d->reg = NULL; }
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_d0_entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE from)
{
    dev_t* d = get_dev(dev);
    if (from != WdfPowerDeviceD3Final && d->fx) PoFxReportDevicePoweredOn(d->fx);
    d->sleeping = d->going_off = FALSE;
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_d0_exit(WDFDEVICE dev, WDF_POWER_DEVICE_STATE to)
{
    get_dev(dev)->going_off = to != WdfPowerDeviceD3Final;
    core_sleep(get_dev(dev));
    if (to != WdfPowerDeviceD3Final) mem_disconnect(get_dev(dev)); /* evt_release takes everything apart */
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID evt_rest(WDFTIMER t) { core_rest(get_dev((WDFDEVICE)WdfTimerGetParentObject(t))); }

_Use_decl_annotations_
VOID evt_create(WDFDEVICE dev, WDFREQUEST r, WDFFILEOBJECT f)
{
    UNREFERENCED_PARAMETER(dev);
    WdfRequestComplete(r, session_init(get_session(f), f));
}

_Use_decl_annotations_
VOID evt_file_cleanup(WDFFILEOBJECT f) { session_close(get_dev(WdfFileObjectGetDevice(f)), get_session(f)); }

static NTSTATUS info(dev_t* d, WDFREQUEST r, size_t* n)
{
    ULONG* start;
    vid_info_t *o, v;
    PLIST_ENTRY e;
    NTSTATUS st = WdfRequestRetrieveInputBuffer(r, sizeof(*start), (PVOID*)&start, NULL);
    if (!NT_SUCCESS(st)) return st;
    if (*start == 2) { st = core_memory(d); if (!NT_SUCCESS(st)) return st; }
    if (*start == 1) { st = core_use(d); if (!NT_SUCCESS(st)) return st; core_release(d); }
    st = WdfRequestRetrieveOutputBuffer(r, sizeof(*o), (PVOID*)&o, NULL);
    if (!NT_SUCCESS(st)) return st;
    RtlZeroMemory(&v, sizeof(v));
    v.api = 1;
    v.running = d->running;
    v.starts = d->starts;
    v.failures = d->failures;
    v.power = d->powered;
    v.faults = (ULONG)d->faults;
    v.start_us = d->start_us;
    WdfWaitLockAcquire(d->list, NULL);
    for (e = d->sessions.Flink; e != &d->sessions; e = e->Flink) ++v.sessions;
    WdfWaitLockRelease(d->list);
    RtlCopyMemory(v.firmware, d->firmware, sizeof(v.firmware));
    *o = v;
    *n = sizeof(*o);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID evt_ioctl(WDFQUEUE q, WDFREQUEST r, size_t out, size_t in, ULONG code)
{
    dev_t* d = get_dev(WdfIoQueueGetDevice(q));
    session_t* s = get_session(WdfRequestGetFileObject(r));
    NTSTATUS st;
    PVOID p;
    size_t n = 0;
    UNREFERENCED_PARAMETER(out);
    switch (code) {
    case VID_INFO: st = info(d, r, &n); break;
    case VID_OPEN:
        st = WdfRequestRetrieveInputBuffer(r, sizeof(vid_open_t), &p, NULL);
        if (NT_SUCCESS(st)) st = session_open(d, s, p);
        break;
    case VID_ALLOC: {
        vid_alloc_t a;
        vid_buffer_t b = { 0 };
        st = WdfRequestRetrieveInputBuffer(r, sizeof(a), &p, NULL);
        if (!NT_SUCCESS(st)) break;
        a = *(vid_alloc_t*)p;
        st = WdfRequestRetrieveOutputBuffer(r, sizeof(b), &p, NULL);
        if (NT_SUCCESS(st)) st = session_alloc(d, s, &a, &b);
        if (NT_SUCCESS(st)) { *(vid_buffer_t*)p = b; n = sizeof(b); }
        break;
    }
    case VID_FREE:
        st = WdfRequestRetrieveInputBuffer(r, sizeof(ULONG), &p, NULL);
        if (NT_SUCCESS(st)) st = session_free(d, s, *(ULONG*)p);
        break;
    case VID_SEND:
        st = WdfRequestRetrieveInputBuffer(r, sizeof(vid_item_t), &p, NULL);
        if (NT_SUCCESS(st)) st = session_send(d, s, p, in);
        break;
    case VID_EVENT:
        st = session_wait(d, s, r);
        if (!NT_SUCCESS(st)) break;
        return;
    case VID_SPEED:
        st = WdfRequestRetrieveInputBuffer(r, sizeof(ULONG), &p, NULL);
        if (!NT_SUCCESS(st)) break;
        if (*(ULONG*)p >= SPEEDS || !s->id) { st = STATUS_INVALID_PARAMETER; break; }
        s->speed = *(ULONG*)p;
        core_set_speed(d);
        break;
    default: st = STATUS_INVALID_DEVICE_REQUEST;
    }
    WdfRequestCompleteWithInformation(r, st, n);
}

_Use_decl_annotations_
NTSTATUS evt_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_OBJECT_ATTRIBUTES a;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDF_FILEOBJECT_CONFIG fc;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_INTERRUPT_CONFIG ic;
    WDF_TIMER_CONFIG tc;
    WDFDEVICE dev;
    dev_t* d;
    NTSTATUS st;
    /* system and administrators everything; everybody else, also restricted and Store programs (browsers decode in a sandbox), reading: that is enough for the commands */
    DECLARE_CONST_UNICODE_STRING(ACCESS, L"D:P(A;;GA;;;SY)(A;;GA;;;BA)(A;;GR;;;WD)(A;;GR;;;RC)(A;;GR;;;AC)(A;;GR;;;S-1-15-2-2)");
    DECLARE_CONST_UNICODE_STRING(NAME, L"\\DosDevices\\Global\\f6vid");
    UNREFERENCED_PARAMETER(drv);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN | FILE_AUTOGENERATED_DEVICE_NAME, TRUE); /* access rules need a name */
    st = WdfDeviceInitAssignSDDLString(init, &ACCESS);
    if (!NT_SUCCESS(st)) return st;
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDevicePrepareHardware = evt_prepare;
    pnp.EvtDeviceReleaseHardware = evt_release;
    pnp.EvtDeviceD0Entry = evt_d0_entry;
    pnp.EvtDeviceD0Exit = evt_d0_exit;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    WDF_FILEOBJECT_CONFIG_INIT(&fc, evt_create, WDF_NO_EVENT_CALLBACK, evt_file_cleanup);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, session_t);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    WdfDeviceInitSetFileObjectConfig(init, &fc, &a);
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, dev_t);
    a.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    d = get_dev(dev);
    d->dev = dev;
    g_dev = d;
    InitializeListHead(&d->sessions);
    KeInitializeEvent(&d->init_done, NotificationEvent, FALSE);
    KeInitializeEvent(&d->version_done, NotificationEvent, FALSE);
    KeInitializeEvent(&d->unpowered, NotificationEvent, FALSE);
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    st = WdfWaitLockCreate(&a, &d->core);
    if (NT_SUCCESS(st)) st = WdfWaitLockCreate(&a, &d->link);
    if (NT_SUCCESS(st)) st = WdfWaitLockCreate(&a, &d->list);
    if (NT_SUCCESS(st)) st = WdfWaitLockCreate(&a, &d->tx);
    if (NT_SUCCESS(st)) st = WdfWaitLockCreate(&a, &d->rx_one);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = evt_ioctl;
    qc.PowerManaged = WdfFalse; /* closing a stream must work at any time; the unit itself has its own switch */
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT(&qc, WdfIoQueueDispatchManual);
    qc.PowerManaged = WdfFalse;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, &d->waiting);
    if (!NT_SUCCESS(st)) return st;
    WDF_INTERRUPT_CONFIG_INIT(&ic, core_isr, NULL);
    ic.EvtInterruptWorkItem = core_irq_work;
    st = WdfInterruptCreate(dev, &ic, WDF_NO_OBJECT_ATTRIBUTES, &d->irq);
    if (!NT_SUCCESS(st)) return st;
    WDF_TIMER_CONFIG_INIT(&tc, evt_rest);
    tc.AutomaticSerialization = FALSE;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    a.ExecutionLevel = WdfExecutionLevelPassive;
    st = WdfTimerCreate(&tc, &a, &d->rest);
    if (!NT_SUCCESS(st)) return st;
    st = power_table_hand_in(d); /* before the device starts: the power driver looks for it then */
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceCreateDeviceInterface(dev, &F6VID, NULL);
    if (NT_SUCCESS(st)) st = WdfDeviceCreateSymbolicLink(dev, &NAME);
    say("---- f6vid %s, %08X", F6VID_VERSION, st);
    return st;
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, evt_add);
    return WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}