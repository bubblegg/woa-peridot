/* The phone's battery as a Windows battery (battery class miniport on the same device). The values come from the ADSP; a question from
 * Windows is answered from the last ones and has them read again when they are older than STALE_MS. Charging itself is done by the
 * ADSP firmware. Windows counts in mWh, the firmware in uAh: converted with the cell's nominal voltage. */
#include "f6pmgl.h"
#include <batclass.h>
#include <wmistr.h>
#include <wmilib.h>

#define TAG 1u
#define NOMINAL_MV 3880u /* 5000 mAh, 19.4 Wh on the cell */
#define STALE_MS 5000u

static BCLASS_QUERY_TAG_CALLBACK query_tag;
static BCLASS_QUERY_INFORMATION_CALLBACK query_info;
static BCLASS_SET_INFORMATION_CALLBACK set_info;
static BCLASS_QUERY_STATUS_CALLBACK query_status;
static BCLASS_SET_STATUS_NOTIFY_CALLBACK set_notify;
static BCLASS_DISABLE_STATUS_NOTIFY_CALLBACK disable_notify;
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS preprocess_ioctl;
static EVT_WDFDEVICE_WDM_IRP_PREPROCESS preprocess_wmi;
static WMI_QUERY_REGINFO_CALLBACK wmi_reginfo;
static WMI_QUERY_DATABLOCK_CALLBACK wmi_datablock;

static __forceinline ULONG mwh(ULONG uah) { return (ULONG)((ULONGLONG)uah * NOMINAL_MV / 1000000u); }

/* mW, negative = the battery is being emptied. Measured: the firmware counts current out of the battery as positive (its charge
 * counter falls by the same amount), and it says "charging" whenever a cable is in, so only the current can be trusted */
static LONG rate_mw(const ULONG* b) { return -(LONG)((LONGLONG)(LONG)b[B_CURR_NOW] * (LONG)(b[B_VOLT_NOW] / 1000) / 1000000); }

static VOID values(dev_ctx_t* c, _Out_writes_(N_BATT) ULONG* b, _Out_ BOOLEAN* online, _Out_ BOOLEAN* valid)
{
    ExAcquireFastMutex(&c->val_lock);
    RtlCopyMemory(b, c->batt, sizeof(c->batt));
    *online = c->usb[U_ONLINE] != 0;
    *valid = c->batt_valid && b[B_PRESENT];
    ExReleaseFastMutex(&c->val_lock);
}

_Use_decl_annotations_
static NTSTATUS query_tag(PVOID ctx, PULONG tag)
{
    ULONG b[N_BATT];
    BOOLEAN on, ok;
    values(ctx, b, &on, &ok);
    *tag = ok ? TAG : BATTERY_TAG_INVALID;
    return ok ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

_Use_decl_annotations_
static NTSTATUS query_info(PVOID ctx, ULONG tag, BATTERY_QUERY_INFORMATION_LEVEL level, LONG at_rate, PVOID out, ULONG len, PULONG ret)
{
    ULONG b[N_BATT], v = 0, n = 0;
    BOOLEAN on, ok;
    BATTERY_INFORMATION bi;
    const VOID* p = NULL;
    values(ctx, b, &on, &ok);
    *ret = 0;
    if (!ok || tag != TAG) return STATUS_NO_SUCH_DEVICE;
    switch (level) {
    case BatteryInformation:
        RtlZeroMemory(&bi, sizeof(bi));
        bi.Capabilities = BATTERY_SYSTEM_BATTERY;
        bi.Technology = 1; /* rechargeable */
        RtlCopyMemory(bi.Chemistry, "LiP", 3);
        bi.DesignedCapacity = mwh(b[B_FULL_DESIGN]);
        bi.FullChargedCapacity = mwh(b[B_FULL]);
        bi.DefaultAlert1 = bi.FullChargedCapacity * 5 / 100;
        bi.DefaultAlert2 = bi.FullChargedCapacity * 10 / 100;
        bi.CycleCount = b[B_CYCLES];
        p = &bi; n = sizeof(bi);
        break;
    case BatteryTemperature: /* 0.1 K */
        v = (ULONG)((LONG)b[B_TEMP] / 10 + 2732);
        p = &v; n = sizeof(v);
        break;
    case BatteryEstimatedTime: { /* seconds; only while it is being emptied */
        LONG r = at_rate ? at_rate : rate_mw(b);
        v = r < 0 ? (ULONG)((ULONGLONG)mwh(b[B_FULL]) * b[B_CAPACITY] / 10000 * 3600 / (ULONG)-r) : BATTERY_UNKNOWN_TIME;
        p = &v; n = sizeof(v);
        break;
    }
    case BatteryDeviceName: p = L"Poco F6"; n = sizeof(L"Poco F6"); break;
    case BatteryManufactureName: p = L"Xiaomi"; n = sizeof(L"Xiaomi"); break;
    case BatteryUniqueID: p = L"F6-1"; n = sizeof(L"F6-1"); break;
    default: return STATUS_INVALID_DEVICE_REQUEST;
    }
    *ret = n;
    if (len < n) return STATUS_BUFFER_TOO_SMALL;
    RtlCopyMemory(out, p, n);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
static NTSTATUS set_info(PVOID ctx, ULONG tag, BATTERY_SET_INFORMATION_LEVEL level, PVOID buf)
{
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(tag); UNREFERENCED_PARAMETER(level); UNREFERENCED_PARAMETER(buf);
    return STATUS_NOT_SUPPORTED;
}

_Use_decl_annotations_
static NTSTATUS query_status(PVOID ctx, ULONG tag, PBATTERY_STATUS s)
{
    dev_ctx_t* c = ctx;
    ULONG b[N_BATT];
    BOOLEAN on, ok;
    LONG r;
    values(c, b, &on, &ok);
    if (!ok || tag != TAG) return STATUS_NO_SUCH_DEVICE;
    if (now_ms() - c->batt_time > STALE_MS) {
        InterlockedExchange(&c->batt_event, 1);
        KeSetEvent(&c->wake, IO_NO_INCREMENT, FALSE);
    }
    r = rate_mw(b);
    s->PowerState = (on ? BATTERY_POWER_ON_LINE : 0) | (r > 0 ? BATTERY_CHARGING : r < 0 ? BATTERY_DISCHARGING : 0);
    if (b[B_CAPACITY] <= 100 && r < 0) s->PowerState |= BATTERY_CRITICAL; /* 1 % */
    s->Capacity = (ULONG)((ULONGLONG)mwh(b[B_FULL]) * b[B_CAPACITY] / 10000);
    s->Voltage = b[B_VOLT_NOW] / 1000;
    s->Rate = r;
    return STATUS_SUCCESS;
}

/* every change is reported anyway, the class driver sorts out what matters */
_Use_decl_annotations_
static NTSTATUS set_notify(PVOID ctx, ULONG tag, PBATTERY_NOTIFY n)
{
    UNREFERENCED_PARAMETER(ctx); UNREFERENCED_PARAMETER(n);
    return tag == TAG ? STATUS_SUCCESS : STATUS_NO_SUCH_DEVICE;
}

_Use_decl_annotations_
static NTSTATUS disable_notify(PVOID ctx)
{
    UNREFERENCED_PARAMETER(ctx);
    return STATUS_SUCCESS;
}

VOID battery_new_values(dev_ctx_t* c, const ULONG* b, const ULONG* u)
{
    BOOLEAN news;
    ExAcquireFastMutex(&c->val_lock);
    news = !c->batt_valid || b[B_CAPACITY] / 100 != c->batt[B_CAPACITY] / 100 || u[U_ONLINE] != c->usb[U_ONLINE] || u[U_CURR_MAX] != c->usb[U_CURR_MAX] ||
           u[U_VOLT_MAX] != c->usb[U_VOLT_MAX] || (rate_mw(b) > 0) != (rate_mw(c->batt) > 0);
    RtlCopyMemory(c->batt, b, sizeof(c->batt));
    RtlCopyMemory(c->usb, u, sizeof(c->usb));
    c->batt_valid = TRUE;
    ExReleaseFastMutex(&c->val_lock);
    c->batt_time = now_ms();
    if (news || (g_verbose && c->batt_time - c->batt_logged > 60000)) {
        c->batt_logged = c->batt_time;
        say("battery %u.%02u %%, %u mV, %d mW, %d.%d C; supply %u: %u mV %u mA, limit %u mV %u mA, type %u/%u", b[B_CAPACITY] / 100, b[B_CAPACITY] % 100, b[B_VOLT_NOW] / 1000,
            rate_mw(b), (LONG)b[B_TEMP] / 100, (LONG)b[B_TEMP] / 10 % 10, u[U_ONLINE], u[U_VOLT_NOW] / 1000, u[U_CURR_NOW] / 1000, u[U_VOLT_MAX] / 1000, u[U_CURR_MAX] / 1000, u[U_TYPE], u[U_ADAPTER]);
    }
    WdfWaitLockAcquire(c->batt_lock, NULL);
    if (c->batt_class) (VOID)BatteryClassStatusNotify(c->batt_class);
    WdfWaitLockRelease(c->batt_lock);
}

/* WMI, the older way programs ask for a battery (root\wmi BatteryStatus and others). All the data comes from Windows' battery class, we only pass
 * the questions on, as in Microsoft's sample "simbatt". */
static WMILIB_CONTEXT wmi = {0, NULL, wmi_reginfo, wmi_datablock, NULL, NULL, NULL, NULL};

_Use_decl_annotations_
static NTSTATUS wmi_reginfo(PDEVICE_OBJECT fdo, PULONG flags, PUNICODE_STRING instance, PUNICODE_STRING* path, PUNICODE_STRING mof, PDEVICE_OBJECT* pdo)
{
    static UNICODE_STRING service;
    UNREFERENCED_PARAMETER(instance);
    UNREFERENCED_PARAMETER(mof);
    RtlInitUnicodeString(&service, WdfDriverGetRegistryPath(WdfGetDriver()));
    *flags = WMIREG_FLAG_INSTANCE_PDO;
    *path = &service;
    *pdo = WdfDeviceWdmGetPhysicalDevice(WdfWdmDeviceGetWdfDeviceHandle(fdo));
    return STATUS_SUCCESS;
}

/* Called from BatteryClassSystemControl in preprocess_wmi, which holds batt_lock: the handle is valid, and the lock must not be taken again. */
_Use_decl_annotations_
static NTSTATUS wmi_datablock(PDEVICE_OBJECT fdo, PIRP irp, ULONG guid, ULONG instance, ULONG count, PULONG lengths, ULONG room, PUCHAR buf)
{
    dev_ctx_t* c = get_ctx(WdfWdmDeviceGetWdfDeviceHandle(fdo));
    NTSTATUS st;
    UNREFERENCED_PARAMETER(instance);
    UNREFERENCED_PARAMETER(count);
    if (!lengths) return WmiCompleteRequest(fdo, irp, STATUS_BUFFER_TOO_SMALL, 2048, IO_NO_INCREMENT); /* enough for the largest block, four texts */
    st = BatteryClassQueryWmiDataBlock(c->batt_class, fdo, irp, guid, lengths, room, buf);
    return st == STATUS_WMI_GUID_NOT_FOUND ? WmiCompleteRequest(fdo, irp, st, 0, IO_NO_INCREMENT) : st;
}

_Use_decl_annotations_
static NTSTATUS preprocess_wmi(WDFDEVICE dev, PIRP irp)
{
    dev_ctx_t* c = get_ctx(dev);
    SYSCTL_IRP_DISPOSITION next = IrpForward;
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    WdfWaitLockAcquire(c->batt_lock, NULL);
    if (c->batt_class) st = BatteryClassSystemControl(c->batt_class, &wmi, WdfDeviceWdmGetDeviceObject(dev), irp, &next);
    WdfWaitLockRelease(c->batt_lock);
    if (next == IrpProcessed) return st;
    if (next == IrpNotCompleted) {
        IoCompleteRequest(irp, IO_NO_INCREMENT);
        return st;
    }
    IoSkipCurrentIrpStackLocation(irp);
    return WdfDeviceWdmDispatchPreprocessedIrp(dev, irp);
}

_Use_decl_annotations_
NTSTATUS battery_start(WDFDEVICE dev)
{
    dev_ctx_t* c = get_ctx(dev);
    BATTERY_MINIPORT_INFO_V1_1 m;
    NTSTATUS st;
    RtlZeroMemory(&m, sizeof(m));
    m.MajorVersion = BATTERY_CLASS_MAJOR_VERSION;
    m.MinorVersion = BATTERY_CLASS_MINOR_VERSION_1;
    m.Context = c;
    m.QueryTag = query_tag;
    m.QueryInformation = query_info;
    m.SetInformation = set_info;
    m.QueryStatus = query_status;
    m.SetStatusNotify = set_notify;
    m.DisableStatusNotify = disable_notify;
    m.Pdo = WdfDeviceWdmGetPhysicalDevice(dev);
    m.Fdo = WdfDeviceWdmGetDeviceObject(dev); /* needed from version 1.1 on */
    WdfWaitLockAcquire(c->batt_lock, NULL);
    st = BatteryClassInitializeDevice((PBATTERY_MINIPORT_INFO)&m, &c->batt_class);
    if (!NT_SUCCESS(st)) c->batt_class = NULL;
    WdfWaitLockRelease(c->batt_lock);
    if (!NT_SUCCESS(st)) {
        say("battery class: %08X", st);
        return STATUS_SUCCESS; /* the USB port must work without it */
    }
    st = IoWMIRegistrationControl(WdfDeviceWdmGetDeviceObject(dev), WMIREG_ACTION_REGISTER);
    if (!NT_SUCCESS(st)) say("battery WMI: %08X", st);
    return STATUS_SUCCESS;
}

_Use_decl_annotations_
VOID battery_stop(WDFDEVICE dev)
{
    dev_ctx_t* c = get_ctx(dev);
    PVOID h;
    if (c->batt_class) (VOID)IoWMIRegistrationControl(WdfDeviceWdmGetDeviceObject(dev), WMIREG_ACTION_DEREGISTER);
    WdfWaitLockAcquire(c->batt_lock, NULL);
    h = c->batt_class;
    c->batt_class = NULL;
    WdfWaitLockRelease(c->batt_lock);
    if (h) (VOID)BatteryClassUnload(h);
}

_Use_decl_annotations_
static NTSTATUS preprocess_ioctl(WDFDEVICE dev, PIRP irp)
{
    dev_ctx_t* c = get_ctx(dev);
    NTSTATUS st = STATUS_NOT_SUPPORTED;
    if (KeGetCurrentIrql() == PASSIVE_LEVEL && IoGetCurrentIrpStackLocation(irp)->Parameters.DeviceIoControl.IoControlCode == IOCTL_F6PMGL_ASK)
        return dev_ioctl(c, irp);
    if (KeGetCurrentIrql() == PASSIVE_LEVEL) {
        WdfWaitLockAcquire(c->batt_lock, NULL);
        if (c->batt_class) st = BatteryClassIoctl(c->batt_class, irp);
        WdfWaitLockRelease(c->batt_lock);
    }
    if (st == STATUS_NOT_SUPPORTED) {
        IoSkipCurrentIrpStackLocation(irp);
        st = WdfDeviceWdmDispatchPreprocessedIrp(dev, irp);
    }
    return st;
}

NTSTATUS battery_init(PWDFDEVICE_INIT init)
{
    NTSTATUS st = WdfDeviceInitAssignWdmIrpPreprocessCallback(init, preprocess_ioctl, IRP_MJ_DEVICE_CONTROL, NULL, 0);
    return NT_SUCCESS(st) ? WdfDeviceInitAssignWdmIrpPreprocessCallback(init, preprocess_wmi, IRP_MJ_SYSTEM_CONTROL, NULL, 0) : st;
}
