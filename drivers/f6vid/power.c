/* f6vid: power through Windows' power framework. Our table of clocks, switches and supplies is handed to the power driver (f6pep) before the device starts, as
 * Qualcomm's own drivers do; component 0 has F0 = on, F1 = off, set 0 = who holds the inner switch, set 1 = speed. */
#include "f6vid.h"
#include "table.h"
C_ASSERT(SPEED_OFF == SPEEDS);

/* {A0E1DD36-DFB9-4C0E-BBAA-78F0746BE181}: the power driver takes tables here (drivers\f6pep\api\resource_ddi.h) */
static const GUID PEP_TABLES = { 0xa0e1dd36, 0xdfb9, 0x4c0e, { 0xbb, 0xaa, 0x78, 0xf0, 0x74, 0x6b, 0xe1, 0x81 } };
typedef struct { INTERFACE i; NTSTATUS (*take)(PVOID table, PVOID unused); } pep_tables_t;

NTSTATUS power_table_hand_in(dev_t* d)
{
    pep_tables_t t;
    ULONG* copy;
    NTSTATUS st = open_interface(d, &PEP_TABLES, NULL, &d->pep);
    if (!NT_SUCCESS(st)) { say("power driver not found: %08X", st); return st; }
    RtlZeroMemory(&t, sizeof(t));
    st = WdfIoTargetQueryForInterface(d->pep, &PEP_TABLES, (PINTERFACE)&t, sizeof(t), 1, NULL);
    if (!NT_SUCCESS(st) || !t.take) { say("power driver takes no table: %08X", st); return NT_SUCCESS(st) ? STATUS_NOT_SUPPORTED : st; }
    copy = ExAllocatePool2(POOL_FLAG_NON_PAGED, POWER_TABLE_BYTES, TAG); /* same form as an answer of an ACPI method */
    if (!copy) return STATUS_INSUFFICIENT_RESOURCES;
    RtlCopyMemory(copy, power_table, POWER_TABLE_BYTES);
    st = t.take(copy, NULL);
    ExFreePoolWithTag(copy, TAG);
    if (t.i.InterfaceDereference) t.i.InterfaceDereference(t.i.Context);
    if (!NT_SUCCESS(st)) say("power table refused: %08X", st);
    return st;
}

static PO_FX_COMPONENT_ACTIVE_CONDITION_CALLBACK fx_active;
static PO_FX_COMPONENT_IDLE_CONDITION_CALLBACK fx_idle;
static PO_FX_COMPONENT_IDLE_STATE_CALLBACK fx_state;
static PO_FX_DEVICE_POWER_REQUIRED_CALLBACK fx_required;
static PO_FX_DEVICE_POWER_NOT_REQUIRED_CALLBACK fx_not_required;
static PO_FX_COMPONENT_PERF_STATE_CALLBACK fx_perf;

_Use_decl_annotations_ static VOID fx_active(PVOID c, ULONG n) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(n); }
_Use_decl_annotations_ static VOID fx_idle(PVOID c, ULONG n) { PoFxCompleteIdleCondition(((dev_t*)c)->fx, n); }
_Use_decl_annotations_ static VOID fx_state(PVOID c, ULONG n, ULONG state)
{   /* the next activation waits until this change is finished in the power driver */
    dev_t* d = c;
    if (state) KeSetEvent(&d->unpowered, 0, FALSE); else KeClearEvent(&d->unpowered);
    PoFxCompleteIdleState(d->fx, n);
}
_Use_decl_annotations_ static VOID fx_required(PVOID c) { PoFxReportDevicePoweredOn(((dev_t*)c)->fx); }
_Use_decl_annotations_ static VOID fx_not_required(PVOID c) { PoFxCompleteDevicePowerNotRequired(((dev_t*)c)->fx); }
_Use_decl_annotations_ static VOID fx_perf(PVOID c, ULONG n, BOOLEAN ok, PVOID r) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(n); if (!ok) InterlockedIncrement(&((dev_t*)c)->faults); }

NTSTATUS power_register(dev_t* d)
{
    PO_FX_COMPONENT_IDLE_STATE idle[2];
    PO_FX_DEVICE_V1 fx;
    PO_FX_PERF_STATE hold[2], speed[SPEEDS + 1];
    struct { PO_FX_COMPONENT_PERF_INFO i; PO_FX_COMPONENT_PERF_SET more; } perf;
    ULONG k;
    NTSTATUS st;
    if (d->fx) return STATUS_SUCCESS;
    RtlZeroMemory(idle, sizeof(idle));
    idle[0].NominalPower = idle[1].NominalPower = PO_FX_UNKNOWN_POWER;
    idle[1].TransitionLatency = 20000; /* 2 ms */
    idle[1].ResidencyRequirement = 100000;
    RtlZeroMemory(&fx, sizeof(fx));
    fx.Version = PO_FX_VERSION_V1;
    fx.ComponentCount = 1;
    fx.ComponentActiveConditionCallback = fx_active;
    fx.ComponentIdleConditionCallback = fx_idle;
    fx.ComponentIdleStateCallback = fx_state;
    fx.DevicePowerRequiredCallback = fx_required;
    fx.DevicePowerNotRequiredCallback = fx_not_required;
    fx.DeviceContext = d;
    fx.Components[0].IdleStateCount = 2;
    fx.Components[0].DeepestWakeableIdleState = 0;
    fx.Components[0].IdleStates = idle;
    st = PoFxRegisterDevice(WdfDeviceWdmGetPhysicalDevice(d->dev), (PPO_FX_DEVICE)&fx, &d->fx);
    if (!NT_SUCCESS(st)) { d->fx = NULL; say("power framework: %08X", st); return st; }
    RtlZeroMemory(&perf, sizeof(perf));
    RtlZeroMemory(hold, sizeof(hold));
    RtlZeroMemory(speed, sizeof(speed));
    hold[0].Value = 1;
    for (k = 0; k < SPEEDS; ++k) speed[k].Value = speed_hz[k];
    perf.i.PerfStateSetsCount = 2;
    perf.i.PerfStateSets[0].Unit = PoFxPerfStateUnitOther;
    perf.i.PerfStateSets[0].Type = PoFxPerfStateTypeDiscrete;
    perf.i.PerfStateSets[0].Discrete.Count = 2;
    perf.i.PerfStateSets[0].Discrete.States = hold;
    (&perf.i.PerfStateSets[0])[1].Unit = PoFxPerfStateUnitFrequency;
    (&perf.i.PerfStateSets[0])[1].Type = PoFxPerfStateTypeDiscrete;
    (&perf.i.PerfStateSets[0])[1].Discrete.Count = SPEEDS + 1;
    (&perf.i.PerfStateSets[0])[1].Discrete.States = speed;
    st = PoFxRegisterComponentPerfStates(d->fx, 0, 0, fx_perf, &perf.i, NULL);
    if (!NT_SUCCESS(st)) { say("speeds not taken: %08X", st); PoFxUnregisterDevice(d->fx); d->fx = NULL; return st; }
    PoFxStartDevicePowerManagement(d->fx);
    return STATUS_SUCCESS;
}

VOID power_unregister(dev_t* d)
{
    if (!d->fx) return;
    PoFxUnregisterDevice(d->fx);
    d->fx = NULL;
}

static VOID change(dev_t* d, ULONG set, ULONG state)
{
    PO_FX_PERF_STATE_CHANGE c;
    RtlZeroMemory(&c, sizeof(c));
    c.Set = set;
    c.StateIndex = state;
    PoFxIssueComponentPerfStateChange(d->fx, PO_FX_FLAG_BLOCKING, 0, &c, NULL);
}

VOID power_speed(dev_t* d, ULONG level) { change(d, 1, min(level, SPEEDS - 1)); }
VOID power_hw_control(dev_t* d, BOOLEAN on) { change(d, 0, on ? 0 : 1); }

VOID power_on(dev_t* d)
{
    PoFxActivateComponent(d->fx, 0, PO_FX_FLAG_BLOCKING);
    change(d, 1, 0); /* full speed for the start, as Linux */
}

VOID power_off(dev_t* d)
{
    LARGE_INTEGER t;
    change(d, 1, SPEEDS);
    PoFxIdleComponent(d->fx, 0, PO_FX_FLAG_BLOCKING);
    /* Windows really switches off about half a second later. Without that a new start finds the unit in its old state */
    if (d->going_off) return; /* going to sleep Windows does not say so any more, the whole phone loses its power */
    t.QuadPart = -30000000LL;
    if (KeWaitForSingleObject(&d->unpowered, Executive, KernelMode, FALSE, &t) != STATUS_SUCCESS) say("the unit's power stays on");
}