/** @file
  Poco F6 (peridot): hands the interrupt controller over to Windows with every core properly awake.

  The phone's own boot stages run on cores 0 and 1 and tell the interrupt controller "this core goes to sleep" (bit
  ProcessorSleep in GICR_WAKER) when they leave. Linux wakes every core's part of the controller itself when it starts;
  Windows expects the firmware to have done it. Without it the hypervisor keeps cores 0 and 1 in the state "waking up" and
  ends every deep sleep of them after some microseconds, thousands of times per second.

  Upstream only clears the bit, and for other chips only. That is not enough here (measured): the hypervisor leaves its
  state only through the whole handshake: awake, asleep (wait for ChildrenAsleep), awake again. No interrupt may be in use
  meanwhile, so it is done at ExitBootServices, after the interrupt driver (TPL_NOTIFY) has switched everything off.

  What was found is left in reserved memory for Windows to read (RESULT_BASE, behind the result of F6AdspDxe).
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define CORES            8
#define GICR_STRIDE      0x40000         // device tree: redistributor-stride
#define GICR_WAKER       0x14
#define PROCESSOR_SLEEP  BIT1
#define CHILDREN_ASLEEP  BIT2

#define RESULT_BASE   0xD4B00100ULL
#define RESULT_MAGIC  0x4B415747         // "GWAK"

typedef struct {
  UINT32    Magic;
  UINT32    Cores;                       // number of cores that needed it
  UINT8     Before[CORES];
  UINT8     Asleep[CORES];               // 6 = the controller confirmed the sleep
  UINT8     After[CORES];                // 0 = awake
} GIC_RESULT;

STATIC
UINT8
Request (
  IN UINTN    Waker,
  IN BOOLEAN  Sleep
  )
{
  UINT32  Want;
  UINTN   Try;

  Want = Sleep ? CHILDREN_ASLEEP : 0;
  if (Sleep) {
    MmioOr32 (Waker, PROCESSOR_SLEEP);
  } else {
    MmioAnd32 (Waker, ~(UINT32)PROCESSOR_SLEEP);
  }

  for (Try = 0; Try < 1000 && (MmioRead32 (Waker) & CHILDREN_ASLEEP) != Want; Try++) {
    MicroSecondDelay (1);
  }

  return (UINT8)MmioRead32 (Waker);
}

STATIC
VOID
EFIAPI
WakeCores (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  volatile GIC_RESULT  *Result;
  UINTN                Waker;
  UINTN                Core;

  Result        = (volatile GIC_RESULT *)(UINTN)RESULT_BASE;
  Result->Magic = 0;
  Result->Cores = 0;

  for (Core = 0; Core < CORES; Core++) {
    Waker                = (UINTN)PcdGet64 (PcdGicRedistributorsBase) + Core * GICR_STRIDE + GICR_WAKER;
    Result->Before[Core] = (UINT8)MmioRead32 (Waker);
    Result->Asleep[Core] = 0;
    if ((Result->Before[Core] & (PROCESSOR_SLEEP | CHILDREN_ASLEEP)) != 0) {
      Result->Cores++;
      Request (Waker, FALSE);
      Result->Asleep[Core] = Request (Waker, TRUE);
      Request (Waker, FALSE);
    }

    Result->After[Core] = (UINT8)MmioRead32 (Waker);
  }

  Result->Magic = RESULT_MAGIC;
  WriteBackDataCacheRange ((VOID *)Result, sizeof (*Result));
}

EFI_STATUS
EFIAPI
F6GicEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Event;

  return gBS->CreateEvent (EVT_SIGNAL_EXIT_BOOT_SERVICES, TPL_CALLBACK, WakeCores, NULL, &Event);
}
