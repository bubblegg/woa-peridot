/** @file
  Poco F6 (peridot): puts the touch chip's two supplies at the right voltage.

  The phone's firmware leaves both on at SD card voltage (2.96 V). The phone has no SD slot; the supplies feed the touch
  chip, and Android sets 1.8 V for its signals (ldob23) and 3.3 V for the chip (ldob13) as soon as it loads. This driver
  does the same with the same request to the power manager (RPMh), once, after the firmware's SD card driver has run.
  Resource addresses come from the phone's command DB; the result is read back from the PMIC. The
  sequence is the one of the phone's own qcom_rpmh.ko and was tried under Windows first.
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define RSC_TCS          0x17A20D00ULL   // apps_rsc drv 2, request slots, 0x2A0 apart
#define CMDDB_BASE       0x81C60000ULL
#define CMDDB_SIZE       0x20000
#define CMDDB_MAGIC      0x0C0330DB
#define SPMI_CORE        0x0C400000ULL
#define SPMI_OBSERVER    0x0C440000ULL   // read only channel, 0x20 per peripheral
#define TOLERANCE_MV     8

typedef struct {
  CHAR8     Name[9];
  UINT32    Ppid;
  UINT32    MilliVolt;
  UINT32    Channel;    // observer channel, 0xFFFFFFFF = not found
  UINT32    Address;    // RPMh address, 0 = not found
} SUPPLY;

STATIC SUPPLY  mSupply[] = {
  { "ldob23\0\0", 0x1D7, 1800, 0xFFFFFFFF, 0 },
  { "ldob13\0\0", 0x1CD, 3300, 0xFFFFFFFF, 0 }
};

STATIC
UINT32
FindChannel (
  IN UINT32  Ppid
  )
{
  UINT32  Index;
  UINT32  Count;
  UINT32  Value;

  if ((MmioRead32 (SPMI_CORE) >> 28) != 7) {
    return 0xFFFFFFFF;
  }

  Count = MmioRead32 (SPMI_CORE + 4) & 0x7FF;
  if (Count > 1024) {
    Count = 1024;
  }

  for (Index = 0; Index < Count; Index++) {
    Value = MmioRead32 (SPMI_CORE + 0x2000 + 4 * Index);
    if ((Value != 0) && (((Value >> 8) & 0xFFF) == Ppid)) {
      return Index;
    }
  }

  return 0xFFFFFFFF;
}

STATIC
UINT32
FindAddress (
  IN CONST CHAR8  *Name
  )
{
  UINT32  Slave;
  UINT32  Index;
  UINT32  Ids;
  UINT32  Count;
  UINT32  Base;
  UINT32  Id[2];

  if (MmioRead32 (CMDDB_BASE + 4) != CMDDB_MAGIC) {
    return 0;
  }

  for (Slave = 0; Slave < 8; Slave++) {
    Ids   = MmioRead32 (CMDDB_BASE + 8 + 16 * Slave);
    Count = MmioRead32 (CMDDB_BASE + 12 + 16 * Slave) >> 16;
    Base  = 0x90 + (Ids >> 16);
    if ((Ids & 0xFFFF) != 4) {
      continue;                                          // 4 = voltage regulators
    }

    for (Index = 0; (Index < Count) && (Base + 24 * Index + 24 <= CMDDB_SIZE); Index++) {
      Id[0] = MmioRead32 (CMDDB_BASE + Base + 24 * Index);
      Id[1] = MmioRead32 (CMDDB_BASE + Base + 24 * Index + 4);
      if (CompareMem (Id, Name, sizeof (Id)) == 0) {
        return MmioRead32 (CMDDB_BASE + Base + 24 * Index + 16);
      }
    }
  }

  return 0;
}

STATIC
BOOLEAN
PmicRead (
  IN  UINT32  Channel,
  IN  UINT32  Offset,
  IN  UINT32  Bytes,
  OUT UINT32  *Value
  )
{
  UINT64  Base;
  UINT32  Status;
  UINTN   Try;

  Base   = SPMI_OBSERVER + 0x20 * Channel;
  Status = 0;
  MmioWrite32 (Base, (1U << 27) | (Offset << 4) | (Bytes - 1));
  for (Try = 0; (Try < 1000) && ((Status & 0xF) == 0); Try++) {
    Status = MmioRead32 (Base + 8);
    MicroSecondDelay (1);
  }

  if ((Status & 0xF) != 1) {
    return FALSE;
  }

  *Value = MmioRead32 (Base + 0x18);
  return TRUE;
}

STATIC
BOOLEAN
SupplyIsRight (
  IN  SUPPLY   *Supply,
  OUT BOOLEAN  *Readable
  )
{
  UINT32  Volt;
  UINT32  Enable;

  *Readable = PmicRead (Supply->Channel, 0x42, 2, &Volt) && PmicRead (Supply->Channel, 0x46, 1, &Enable);
  if (!*Readable) {
    return FALSE;
  }

  Volt &= 0xFFFF;
  return (BOOLEAN)(((Enable & 0x80) != 0) && (Volt + TOLERANCE_MV >= Supply->MilliVolt) && (Volt <= Supply->MilliVolt + TOLERANCE_MV));
}

/**
  Sends one request in a slot of its own. Slot 0 belongs to the firmware's RpmhDxe, which sets it up once and answers its
  interrupt: using it here stopped the start (2026-12-23). So only a slot is taken that is idle, empty and has no
  interrupt enabled, and all its settings are put back.
**/
STATIC
BOOLEAN
Request (
  IN UINT32  Address,
  IN UINT32  Data
  )
{
  STATIC CONST UINT32  Saved[] = { 0x20, 0x34, 0x38, 0x3C };
  UINT32               Old[ARRAY_SIZE (Saved)];
  UINT32               OldControl;
  UINT32               Status;
  UINT32               Slot;
  UINT64               Tcs;
  UINTN                Try;
  BOOLEAN              Stored;

  for (Slot = 2; Slot > 0; Slot--) {
    Tcs = RSC_TCS + 0x2A0 * Slot;
    if (((MmioRead32 (RSC_TCS) & (1U << Slot)) == 0) && (MmioRead32 (Tcs + 0x28) == 1) &&
        (MmioRead32 (Tcs + 0x2C) == 0) && ((MmioRead32 (Tcs + 0x24) & (1U << 24)) == 0)) {
      break;
    }
  }

  if (Slot == 0) {
    return FALSE;
  }

  OldControl = MmioRead32 (Tcs + 0x24);
  for (Try = 0; Try < ARRAY_SIZE (Saved); Try++) {
    Old[Try] = MmioRead32 (Tcs + Saved[Try]);
  }

  MmioWrite32 (Tcs + 0x24, 0);
  MmioWrite32 (Tcs + 0x34, 0x10108);                     // write, answer wanted, 8 bytes
  MmioWrite32 (Tcs + 0x38, Address);
  MmioWrite32 (Tcs + 0x3C, Data);
  Status = 0;
  Stored = (BOOLEAN)((MmioRead32 (Tcs + 0x38) == Address) && (MmioRead32 (Tcs + 0x3C) == Data));
  if (Stored) {
    MmioWrite32 (Tcs + 0x20, 1);
    MmioWrite32 (Tcs + 0x2C, 1);
    MmioWrite32 (Tcs + 0x24, 1U << 16);
    MmioWrite32 (Tcs + 0x24, (1U << 16) | (1U << 24));
    for (Try = 0; Try < 1000; Try++) {
      Status = MmioRead32 (Tcs + 0x40);
      if ((Status & 0x10000) != 0) {
        break;
      }

      MicroSecondDelay (10);
    }

    MmioWrite32 (Tcs + 0x24, 1U << 16);
    MmioWrite32 (Tcs + 0x24, 0);
    MmioWrite32 (RSC_TCS + 0x08, 1U << Slot);            // only this slot's own completion flag
    MmioWrite32 (Tcs + 0x2C, 0);
  }

  for (Try = 0; Try < ARRAY_SIZE (Saved); Try++) {
    MmioWrite32 (Tcs + Saved[Try], Old[Try]);
  }

  MmioWrite32 (Tcs + 0x24, OldControl);
  return (BOOLEAN)((Status & 0x10000) != 0);
}

EFI_STATUS
EFIAPI
F6PowerEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_TPL  OldTpl;
  UINTN    Index;
  BOOLEAN  Readable;
  BOOLEAN  Sent;

  for (Index = 0; Index < ARRAY_SIZE (mSupply); Index++) {
    mSupply[Index].Channel = FindChannel (mSupply[Index].Ppid);
    mSupply[Index].Address = FindAddress (mSupply[Index].Name);
    if ((mSupply[Index].Channel == 0xFFFFFFFF) || (mSupply[Index].Address == 0)) {
      DEBUG ((DEBUG_ERROR, "F6Power: %a not found, supplies left alone\n", mSupply[Index].Name));
      return EFI_NOT_FOUND;
    }
  }

  for (Index = 0; Index < ARRAY_SIZE (mSupply); Index++) {
    OldTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);
    Sent   = FALSE;
    if (!SupplyIsRight (&mSupply[Index], &Readable) && Readable) {
      Sent = Request (mSupply[Index].Address, mSupply[Index].MilliVolt);
      if (Sent) {
        Sent = Request (mSupply[Index].Address + 4, 1);
      }
    }

    gBS->RestoreTPL (OldTpl);
    DEBUG ((DEBUG_WARN, "F6Power: %a readable %d, request sent %d\n", mSupply[Index].Name, Readable, Sent));
  }

  return EFI_SUCCESS;
}
