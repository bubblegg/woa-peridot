/* f6load: tells Qualcomm's Wi-Fi processor driver that the processor is loaded. ACPI\F6WA0009 (\_SB.PILC).
 *
 * qcsubsys7280 reports a processor that it finds running to the driver behind the interface PIL_TZ (Qualcomm's loader qcpil) and treats the
 * processor as failed when nobody answers. qcpil only keeps a record of it: no hardware, no call into the secure world (read in qcpil.sys,
 * 4a010 -> 51bc8). qcpil itself cannot be used here: it offers PIL_TZ only when Qualcomm's secure world driver QcTrEE_i offers its services, and
 * that one needs the secure app qcom.tz.tpm, which this phone does not have.
 *
 * Request 0x9C412434, no input, output 8 bytes: lowest and highest version of the interface, 1 and 4 as in qcpil (4a420). Asked first, on arrival.
 * Request 0x9C41245C, input 20 bytes: GUID of the image, number of the processor in the secure world (WPSS = 6). No output.
 * Everything else (load, start, stop, dump) is refused: the phone's firmware loads the WPSS, nothing here can load it again. Reloading it after
 * a crash would be the next step; Android does that with the secure world calls for processor 6.
 *
 * Second task (zap.c): the graphics driver's requests 0x9C41241C / 08 / 10, load and stop the protected 3D firmware (number 13).
 *
 * and the same for the firmware of the video unit (number 9) with the two secure calls the video part needs (0xC35140DC).
 * Third task (cache.c): the graphics driver's parts of the shared cache.
 * Fourth task (wifi.c): what the Wi-Fi processor needs to be able to sleep.
 *
 * Log: C:\f6dev\logs\f6load.log
 */
#include <ntddk.h>
#include <wdf.h>
#include <wdmsec.h>
#include <ntstrsafe.h>
#include "f6load.h"

#define REQ_VERSIONS 0x9C412434u
#define REQ_ALREADY_LOADED 0x9C41245Cu
#define REQ_LOAD 0x9C41241Cu
#define REQ_STOP 0x9C412408u
#define REQ_STATE 0x9C412410u
#define REQ_SECURE 0xC35140DCu /* in 0x58 bytes: number of the call, ten values; out 0x20 bytes */
#define WPSS_NUMBER 6u

/* {E2EB84C1-4068-4994-A48F-F3AC0D38DC29} */
static const GUID PIL_TZ = { 0xe2eb84c1, 0x4068, 0x4994, { 0xa4, 0x8f, 0xf3, 0xac, 0x0d, 0x38, 0xdc, 0x29 } };

#pragma pack(push, 4)
typedef struct { GUID image; ULONG number; } loaded_t;
#pragma pack(pop)
C_ASSERT(sizeof(loaded_t) == 20);

typedef struct { GUID image; ULONG number; WCHAR path[260]; } load_t;
C_ASSERT(sizeof(load_t) == 0x21C);

/* {C7E8FDE3-884C-42C4-8226-BBD6AF3E2281}: the image the graphics driver asks for */
static const GUID ZAP_IMAGE = { 0xc7e8fde3, 0x884c, 0x42c4, { 0x82, 0x26, 0xbb, 0xd6, 0xaf, 0x3e, 0x22, 0x81 } };

/* {A5FA4C42-185D-48E8-BF69-50CEAA8E0D82}: the firmware of the video unit */
static const GUID VIDEO_IMAGE = { 0xa5fa4c42, 0x185d, 0x48e8, { 0xbf, 0x69, 0x50, 0xce, 0xaa, 0x8e, 0x0d, 0x82 } };

/* {41C66D2A-A9F1-40CA-A329-AE096C03EE68}: who passes the graphics driver's calls for the video unit on */
static const GUID SECURE_CALLS = { 0x41c66d2a, 0xa9f1, 0x40ca, { 0xa3, 0x29, 0xae, 0x09, 0x6c, 0x03, 0xee, 0x68 } };

typedef struct { WDFSPINLOCK lock; BOOLEAN loaded; GUID image; } dev_ctx_t;
WDF_DECLARE_CONTEXT_TYPE_WITH_NAME(dev_ctx_t, get_ctx)

DRIVER_INITIALIZE DriverEntry;
EVT_WDF_DRIVER_DEVICE_ADD evt_add;
EVT_WDF_DEVICE_D0_ENTRY evt_d0_entry;
EVT_WDF_DEVICE_PREPARE_HARDWARE evt_prepare;
EVT_WDF_DEVICE_RELEASE_HARDWARE evt_release;
EVT_WDF_OBJECT_CONTEXT_CLEANUP evt_cleanup;
EVT_WDF_IO_QUEUE_IO_DEVICE_CONTROL evt_ioctl;
EVT_WDF_IO_QUEUE_IO_INTERNAL_DEVICE_CONTROL evt_internal;

VOID say(_In_z_ _Printf_format_string_ PCSTR fmt, ...)
{
    UNICODE_STRING path = RTL_CONSTANT_STRING(L"\\??\\C:\\f6dev\\logs\\f6load.log");
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK io;
    HANDLE h;
    CHAR line[200];
    LARGE_INTEGER now;
    TIME_FIELDS tf;
    size_t n = 0;
    va_list ap;
    if (KeGetCurrentIrql() != PASSIVE_LEVEL) return;
    KeQuerySystemTime(&now);
    ExSystemTimeToLocalTime(&now, &now);
    RtlTimeToTimeFields(&now, &tf);
    (VOID)RtlStringCbPrintfA(line, sizeof(line), "%02u:%02u:%02u.%03u ", tf.Hour, tf.Minute, tf.Second, tf.Milliseconds);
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

static NTSTATUS already_loaded(dev_ctx_t* c, WDFREQUEST req)
{
    static const GUID none = { 0 };
    loaded_t* in;
    size_t len;
    GUID g;
    ULONG number;
    BOOLEAN again;
    NTSTATUS st = WdfRequestRetrieveInputBuffer(req, sizeof(*in), (PVOID*)&in, &len);
    if (!NT_SUCCESS(st)) return st;
    if (len != sizeof(*in)) return STATUS_INVALID_PARAMETER;
    g = in->image;
    number = in->number;
    if (IsEqualGUID(&g, &none)) st = STATUS_INVALID_PARAMETER;
    else if (number != WPSS_NUMBER) st = STATUS_NOT_SUPPORTED; /* the only processor this driver knows to be loaded */
    if (!NT_SUCCESS(st)) { say("processor %u reported as loaded: refused, %08X", number, st); return st; }
    WdfSpinLockAcquire(c->lock);
    again = c->loaded;
    c->loaded = TRUE;
    c->image = g;
    WdfSpinLockRelease(c->lock);
    say("processor %u is loaded, image {%08lX-%04X-%04X-...%02X%02X}%s", number, g.Data1, g.Data2, g.Data3, g.Data4[6], g.Data4[7], again ? ", again" : "");
    wifi_loaded();
    return STATUS_SUCCESS;
}

static NTSTATUS versions(WDFREQUEST req, size_t* n)
{
    ULONG* out;
    NTSTATUS st = WdfRequestRetrieveOutputBuffer(req, 2 * sizeof(ULONG), (PVOID*)&out, NULL);
    if (!NT_SUCCESS(st)) return st;
    out[0] = 1;
    out[1] = 4;
    *n = 2 * sizeof(ULONG);
    say("asked for the versions: 1 to 4");
    return STATUS_SUCCESS;
}

static NTSTATUS load(WDFREQUEST req, size_t* n)
{
    load_t* in;
    ULONG64* out;
    ULONG number;
    size_t len;
    NTSTATUS st = WdfRequestRetrieveInputBuffer(req, sizeof(*in), (PVOID*)&in, &len);
    if (!NT_SUCCESS(st)) return st;
    number = in->number;
    if (!(number == ZAP_NUMBER && IsEqualGUID(&in->image, &ZAP_IMAGE)) && !(number == VIDEO_NUMBER && IsEqualGUID(&in->image, &VIDEO_IMAGE))) { say("load of processor %u: not supported", in->number); wifi_look(); return STATUS_NOT_SUPPORTED; }
    st = RtlStringCchLengthW(in->path, RTL_NUMBER_OF(in->path), &len);
    if (!NT_SUCCESS(st)) return STATUS_INVALID_PARAMETER;
    st = zap_load(number, in->path); /* before the output is touched: input and output share one buffer */
    if (!NT_SUCCESS(st)) return st;
    st = WdfRequestRetrieveOutputBuffer(req, sizeof(*out), (PVOID*)&out, NULL);
    if (!NT_SUCCESS(st)) return st;
    *out = number;
    *n = sizeof(*out);
    return st;
}

static NTSTATUS stop(WDFREQUEST req)
{
    GUID* in;
    NTSTATUS st = WdfRequestRetrieveInputBuffer(req, sizeof(*in), (PVOID*)&in, NULL);
    if (!NT_SUCCESS(st)) return st;
    if (IsEqualGUID(in, &ZAP_IMAGE)) return zap_stop(ZAP_NUMBER);
    if (IsEqualGUID(in, &VIDEO_IMAGE)) return zap_stop(VIDEO_NUMBER);
    say("stop of another processor: not supported");
    wifi_look();
    return STATUS_NOT_SUPPORTED;
}

static NTSTATUS state(WDFREQUEST req, size_t* n)
{
    ULONG* out;
    NTSTATUS st = WdfRequestRetrieveOutputBuffer(req, sizeof(*out), (PVOID*)&out, NULL);
    if (!NT_SUCCESS(st)) return st;
    *out = 0;
    *n = sizeof(*out);
    return st;
}

static NTSTATUS secure(WDFREQUEST req, size_t* n)
{
    ULONG64 in[11], out[4];
    PVOID p;
    NTSTATUS st = WdfRequestRetrieveInputBuffer(req, sizeof(in), &p, NULL);
    if (!NT_SUCCESS(st)) return st;
    RtlCopyMemory(in, p, sizeof(in)); /* input and output share one buffer */
    st = WdfRequestRetrieveOutputBuffer(req, sizeof(out), &p, NULL);
    if (!NT_SUCCESS(st)) return st;
    st = video_call(in, out);
    if (!NT_SUCCESS(st)) return st;
    RtlCopyMemory(p, out, sizeof(out));
    *n = sizeof(out);
    return st;
}

static VOID answer(WDFQUEUE q, WDFREQUEST req, ULONG code)
{
    NTSTATUS st;
    size_t n = 0;
    if (code == REQ_VERSIONS) st = versions(req, &n);
    else if (code == REQ_ALREADY_LOADED) st = already_loaded(get_ctx(WdfIoQueueGetDevice(q)), req);
    else if (code == REQ_LOAD) st = load(req, &n);
    else if (code == REQ_STOP) st = stop(req);
    else if (code == REQ_STATE) st = state(req, &n);
    else if (code == REQ_SECURE) st = secure(req, &n);
    else {
        st = STATUS_NOT_SUPPORTED;
        say("request %08X: not supported", code);
        wifi_look();
    }
    WdfRequestCompleteWithInformation(req, st, n);
}

_Use_decl_annotations_
VOID evt_ioctl(WDFQUEUE q, WDFREQUEST req, size_t out, size_t in, ULONG code)
{
    UNREFERENCED_PARAMETER(out);
    UNREFERENCED_PARAMETER(in);
    answer(q, req, code);
}

_Use_decl_annotations_
VOID evt_internal(WDFQUEUE q, WDFREQUEST req, size_t out, size_t in, ULONG code)
{
    UNREFERENCED_PARAMETER(out);
    UNREFERENCED_PARAMETER(in);
    answer(q, req, code);
}

_Use_decl_annotations_
NTSTATUS evt_d0_entry(WDFDEVICE dev, WDF_POWER_DEVICE_STATE from)
{
    UNREFERENCED_PARAMETER(dev);
    if (from != WdfPowerDeviceD3Final) cache_wake();
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_prepare(WDFDEVICE dev, WDFCMRESLIST raw, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(raw);
    UNREFERENCED_PARAMETER(translated);
    (VOID)wifi_start(dev); /* without it Wi-Fi works as before, only the chip never sleeps */
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
NTSTATUS evt_release(WDFDEVICE dev, WDFCMRESLIST translated)
{
    UNREFERENCED_PARAMETER(dev);
    UNREFERENCED_PARAMETER(translated);
    wifi_stop();
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID evt_cleanup(WDFOBJECT dev)
{
    UNREFERENCED_PARAMETER(dev);
    cache_stop();
}

_Use_decl_annotations_
NTSTATUS evt_add(WDFDRIVER drv, PWDFDEVICE_INIT init)
{
    WDF_OBJECT_ATTRIBUTES a;
    WDF_IO_QUEUE_CONFIG qc;
    WDF_PNPPOWER_EVENT_CALLBACKS pnp;
    WDFDEVICE dev;
    NTSTATUS st;
    UNREFERENCED_PARAMETER(drv);
    WdfDeviceInitSetCharacteristics(init, FILE_DEVICE_SECURE_OPEN | FILE_AUTOGENERATED_DEVICE_NAME, TRUE); /* access rules need a name */
    st = WdfDeviceInitAssignSDDLString(init, &SDDL_DEVOBJ_SYS_ALL_ADM_ALL);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT_CONTEXT_TYPE(&a, dev_ctx_t);
    a.ExecutionLevel = WdfExecutionLevelPassive; /* files, waiting and calls into the secure world */
    a.EvtCleanupCallback = evt_cleanup;
    zap_init();
    WDF_PNPPOWER_EVENT_CALLBACKS_INIT(&pnp);
    pnp.EvtDeviceD0Entry = evt_d0_entry;
    pnp.EvtDevicePrepareHardware = evt_prepare;
    pnp.EvtDeviceReleaseHardware = evt_release;
    WdfDeviceInitSetPnpPowerEventCallbacks(init, &pnp);
    st = WdfDeviceCreate(&init, &a, &dev);
    if (!NT_SUCCESS(st)) return st;
    WDF_OBJECT_ATTRIBUTES_INIT(&a);
    a.ParentObject = dev;
    a.ExecutionLevel = WdfExecutionLevelInheritFromParent;
    st = WdfSpinLockCreate(&a, &get_ctx(dev)->lock);
    if (!NT_SUCCESS(st)) return st;
    WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(&qc, WdfIoQueueDispatchParallel);
    qc.EvtIoDeviceControl = evt_ioctl;
    qc.EvtIoInternalDeviceControl = evt_internal;
    st = WdfIoQueueCreate(dev, &qc, WDF_NO_OBJECT_ATTRIBUTES, WDF_NO_HANDLE);
    if (!NT_SUCCESS(st)) return st;
    st = WdfDeviceCreateDeviceInterface(dev, &PIL_TZ, NULL); /* its arrival is what qcsubsys waits for */
    say("---- f6load ready, %08X", st);
    if (NT_SUCCESS(st)) st = WdfDeviceCreateDeviceInterface(dev, &SECURE_CALLS, NULL);
    if (NT_SUCCESS(st)) (VOID)cache_start(dev); /* without it the graphics driver works as before */
    return st;
}

_Use_decl_annotations_
NTSTATUS DriverEntry(PDRIVER_OBJECT drv, PUNICODE_STRING reg)
{
    WDF_DRIVER_CONFIG cfg;
    WDF_DRIVER_CONFIG_INIT(&cfg, evt_add);
    return WdfDriverCreate(drv, reg, WDF_NO_OBJECT_ATTRIBUTES, &cfg, WDF_NO_HANDLE);
}
