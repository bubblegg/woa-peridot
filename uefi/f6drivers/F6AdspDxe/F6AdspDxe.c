/** @file
  Poco F6 (peridot): starts the ADSP before Windows.

  On this phone the ADSP firmware owns the USB-C port, power delivery, charging and the battery. The phone's own firmware
  starts it with one call to its image loader (QcomChargerDxe, ChargerLibTarget_LoadChargerFW); Android starts it again
  later. Under Windows nobody did. This driver makes the same call once, right before the boot loader runs. The loader
  reads the signed image from modem_a (uefipil.cfg), lets TrustZone check it and releases the processor.

  The loader finds a partition by name only through Qualcomm's "partition record" interface, which the phone's own partition
  driver publishes and the standard one in this UEFI does not. The entry for modem_a is therefore published here as well.

  The battery check is not made here: the phone's OneWireDxe looks for a chip on GPIO 127 which this model does not have (-201).
  The real one goes through the ADSP to the gauge chip, see check_battery in the Windows driver f6pmgl.

  What happened is left in reserved memory for Windows to read (RESULT_BASE, in the unused Display_Demura area).

  Built with F6_WPSS (build_uefi.ps1 -Wpss) it starts the Wi-Fi processor (WPSS) the same way, after the ADSP and whatever came of
  that; its note lies at WPSS_BASE. The signed image is modem_a \image\qca6750\wpss, as in Android's device tree.

  Then it also lets the Wi-Fi card reach the memory (AttachStream). The SMMU blocks every device without an entry of its own; the phone's
  UEFI makes one for UFS, USB, crypto and the SD card (HALIOMMUDxe, by names from /soc/iort of its device tree), and that list has no Wi-Fi.

  Built with F6_SOUND (build_uefi.ps1 -Sound) the audio processor gets its entries the same way.

  Built with F6_LLCC (build_uefi.ps1 -Llcc) the shared cache is divided as Android's llcc-qcom.ko does it (CacheSetup). Slice 12 keeps the audio
  processor's own sleep code (memory 0xFF800000); nobody else sets it up, the registers still hold their reset values under Windows.**/

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/PartitionInfo.h>

#define RESULT_BASE   0xD4B00000ULL
#define RESULT_MAGIC  0x50534441          // "ADSP"
#define WPSS_BASE     0xD4B00040ULL
#define WPSS_MAGIC    0x53535057          // "WPSS"
#define SMMU_NOTE     0xD4B00080ULL
#define SMMU_MAGIC    0x554D4D53          // "SMMU"
#define SOUND_NOTE1   0xD4B000A0ULL
#define SOUND_NOTE2   0xD4B000C0ULL
#define SENS_NOTE1    0xD4B00100ULL
#define SENS_NOTE2    0xD4B00120ULL
#define AUDIO_NOTE1   0xD4B00200ULL
#define AUDIO_NOTE2   0xD4B00220ULL

// apps-smmu@15000000; stream and mask of qcom,wcn6750: iommus = <&apps_smmu 0x1400 0x1>
#define SMMU_REG(o)   (*(volatile UINT32 *)(UINTN)(0x15000000ULL + (o)))
#define WIFI_STREAM   0x1400U
#define WIFI_MASK     0x1U
// qcom,msm-audio-ion: iommus = <&apps_smmu 0x1001 0x80>, <&apps_smmu 0x1061 0x0>, also dma-coherent
#define SOUND_STREAM1 0x1001U
#define SOUND_MASK1   0x80U
#define SOUND_STREAM2 0x1061U
#define SOUND_MASK2   0x0U
// qcom,msm_fastrpc_compute_cb11 (pd-type 3, the sensor part): iommus = <&apps_smmu 0x1004 0x80>, <&apps_smmu 0x1044 0x20>, dma-coherent
#define SENS_STREAM1  0x1004U
#define SENS_MASK1    0x80U
#define SENS_STREAM2  0x1044U
#define SENS_MASK2    0x20U
// qcom,msm_fastrpc_compute_cb12 (pd-type 2, the audio part fetches its loadable modules): iommus = <&apps_smmu 0x1005 0x80>, <&apps_smmu 0x1045 0x20>, dma-coherent
// Entries of their own, but the sensor part's banks (same settings, no translation): Qualcomm's driver in Windows needs banks 10-14 for the video unit. With two
// more taken here it refuses the whole unit (E046020D): no graphics, no video, no Bluetooth. One wider entry for both parts does not work either: the hypervisor
// takes an entry only with exactly the stream and mask of the device tree, a write with mask 0x81 or 0x21 ends in an abort (both measured 2027-01-02)
#define AUDIO_STREAM1 0x1005U
#define AUDIO_MASK1   0x80U
#define AUDIO_STREAM2 0x1045U
#define AUDIO_MASK2   0x20U
// Not translated, but marked: bits 5-7 report faults; bit 20 + 0xF in 16-19 = ordinary write-back memory, 2 in 22-23 = shared with the processors.
// The device tree says "dma-coherent" for this card, Android gets the same through its page tables.
#define SMMU_PASS     0x009F00E0U
#define SMMU_ID0      0x20
#define SMMU_ID1      0x24
#define SMMU_SMR(n)   (0x800 + 4 * (n))
#define SMMU_S2CR(n)  (0xC00 + 4 * (n))

#define CACHE_NOTE    0xD4B000E0ULL
#define CACHE_MAGIC   0x43434C4C          // "LLCC"
#define CACHE_INFO    (*(volatile UINT32 *)(UINTN)0x2503400CULL)                // bits 28-31: number of banks
#define CACHE_REG(o)  (*(volatile UINT32 *)(UINTN)(0x25800000ULL + (o)))        // all banks at once
#define SPMI_REG(o)   (*(volatile UINT32 *)(UINTN)(0x0C400000ULL + (o)))   // arbiter to the power chips, version 7
#define SPMI_OWNER    0x2D000             // owner of each channel, bits 0-2; 0 = us
#define SPMI_READ     0x40000             // 0x20 per channel, read only
#define SPMI_WRITE    0x100000            // 0x1000 per channel
#define CLOCK_PIN     0x0BA               // pmk8550 (slave 0) GPIO 3, 0xBA00
typedef
EFI_STATUS
(EFIAPI *PIL_PROCESS_IMAGE) (
  IN CHAR16  *Name
  );

typedef struct {
  UINT64               Revision;
  PIL_PROCESS_IMAGE    ProcessImage;      // the entry QcomChargerDxe uses (offset 8); the others are not needed
} PIL_PROTOCOL;

typedef struct {
  UINT32    Magic;
  UINT32    Step;                         // 1 event ran, 2 loader found, 3 modem_a published, 4 loader returned
  UINT64    Status;
  UINT64    MicroSeconds;
  UINT32    ClockPin;                     // WPSS record only: 1 = the 32 kHz clock output is on, 2 = the Bluetooth switch is ours
} ADSP_RESULT;

typedef struct {
  UINT32    Magic;
  UINT32    Result;                       // 0 done, 1 had an entry already, 2 unknown layout, 3 no free bank, 4 no free entry, 5 not taken over
  UINT32    Entry;
  UINT32    Bank;
  UINT32    Smr;                          // read back
  UINT32    S2cr;
  UINT32    Cbar;
  UINT32    Sctlr;
} SMMU_RESULT;

STATIC EFI_GUID  mPilProtocolGuid = {
  0x1F4F1DA3, 0x4D8D, 0x4894, { 0xBA, 0x2A, 0x13, 0xD3, 0x20, 0x7F, 0x97, 0x39 }
};

STATIC EFI_GUID  mPartitionRecordGuid = {
  0xFE2555BE, 0xD716, 0x4686, { 0xB9, 0xD0, 0x79, 0xDB, 0x59, 0x21, 0xB7, 0x0D }
};

STATIC
EFI_STATUS
PublishPartition (
  IN CONST CHAR16  *Name
  )
{
  EFI_PARTITION_INFO_PROTOCOL  *Info;
  EFI_PARTITION_ENTRY          *Entry;
  EFI_HANDLE                   *Handles;
  EFI_HANDLE                   Found;
  EFI_STATUS                   Status;
  UINTN                        Count;
  UINTN                        Index;
  VOID                         *Old;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gEfiPartitionInfoProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Found = NULL;
  Entry = NULL;
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiPartitionInfoProtocolGuid, (VOID **)&Info)) ||
        (Info->Type != PARTITION_TYPE_GPT) || (StrnCmp (Info->Info.Gpt.PartitionName, Name, 36) != 0)) {
      continue;
    }

    if (Found != NULL) {                  // never guess between two
      Status = EFI_ABORTED;
      break;
    }

    Found = Handles[Index];
    Entry = &Info->Info.Gpt;
  }

  FreePool (Handles);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Found == NULL) {
    return EFI_NOT_FOUND;
  }

  if (!EFI_ERROR (gBS->HandleProtocol (Found, &mPartitionRecordGuid, &Old))) {
    return EFI_SUCCESS;
  }

  return gBS->InstallProtocolInterface (&Found, &mPartitionRecordGuid, EFI_NATIVE_INTERFACE, Entry);
}

#ifdef F6_LLCC
/**
  Divides the shared cache (LLCC, version 5.0): table cliffs_data, registers, values and order of Android's llcc-qcom.ko
  (qcom_llcc_cfg_program, llcc_slice_activate). Android does it at every start before it starts the audio processor.
**/
STATIC
VOID
CacheSetup (
  VOID
  )
{
  // slice, size in KB, priority, fixed size, bonus ways, reserved ways, mode, switched on at the start, then bits of the registers listed in Bit[]
  STATIC CONST struct {
    UINT32    Slice;
    UINT32    Size;
    UINT32    Priority;
    UINT32    Fixed;
    UINT32    Bonus;
    UINT32    Reserved;
    UINT32    Mode;
    BOOLEAN   On;
    BOOLEAN   WriteId;                    // 0x21F20 and 0x21F2C
    BOOLEAN   OneWay;                     // 0x21F1C
  } Set[] = {
    { 0x01, 0xC80, 0, 0, 0x3FFF, 0,      0, TRUE,  FALSE, FALSE },
    { 0x02, 0x080, 3, 1, 0x3FFF, 0,      0, FALSE, FALSE, FALSE },
    { 0x06, 0x100, 1, 1, 0x3FFF, 0,      0, FALSE, FALSE, FALSE },
    { 0x19, 0x400, 3, 0, 0x3FFF, 0,      0, FALSE, FALSE, FALSE },
    { 0x0B, 0x100, 1, 1, 0x3FFF, 0,      0, FALSE, FALSE, FALSE },
    { 0x09, 0xC80, 1, 0, 0x3FFF, 0,      0, FALSE, TRUE,  FALSE },
    { 0x12, 0x200, 1, 1, 0x3FFF, 0,      0, TRUE,  FALSE, FALSE },
    { 0x10, 0xE00, 1, 1, 0x3FFF, 0,      2, FALSE, FALSE, FALSE },
    { 0x18, 0x400, 3, 1, 0x3FFF, 0,      0, FALSE, FALSE, FALSE },
    { 0x1B, 0x100, 3, 1, 0x3FFF, 0,      0, FALSE, FALSE, FALSE },
    { 0x1D, 0x040, 1, 1, 0x3C00, 0,      0, FALSE, FALSE, TRUE  },
    { 0x1F, 0x200, 1, 1, 0x3FFF, 0,      0, TRUE,  FALSE, FALSE },
    { 0x04, 0x100, 3, 1, 0x000F, 0,      0, FALSE, FALSE, FALSE },
    { 0x07, 0x600, 2, 1, 0x3FF0, 0,      2, FALSE, FALSE, FALSE },
    { 0x1E, 0x080, 3, 1, 0x3FFF, 0,      0, TRUE,  FALSE, TRUE  },
    { 0x03, 0x800, 1, 1, 0x3FFF, 0,      2, FALSE, FALSE, FALSE },
    { 0x0C, 0xD00, 7, 1, 0,      0x1FFF, 0, FALSE, FALSE, FALSE }         // the audio processor's own memory in the cache
  };
  STATIC CONST UINT32  Bit[] = { 0x21F0C, 0x21F10, 0x21F14, 0x21F18, 0x21F1C, 0x21F24, 0x21F28, 0x21F30 };
  volatile UINT32      *Note;
  UINT32               Banks;
  UINT32               WriteId;
  UINT32               Slice;
  UINT32               Value;
  UINT32               Done;
  UINTN                Index;
  UINTN                Reg;
  UINTN                Try;

  Note    = (volatile UINT32 *)(UINTN)CACHE_NOTE;
  Note[0] = CACHE_MAGIC;
  Note[1] = 1;                            // begun
  Note[2] = CACHE_INFO;
  Note[3] = 0;                            // slices switched on
  WriteBackDataCacheRange ((VOID *)Note, 32);
  Banks   = CACHE_INFO >> 28;
  WriteId = 0;
  if (Banks != 4) {                       // not this chip
    Note[1] = 2;
    WriteBackDataCacheRange ((VOID *)Note, 32);
    return;
  }

  for (Index = 0; Index < ARRAY_SIZE (Set); Index++) {
    Slice = Set[Index].Slice;
    CACHE_REG (0x21004 + 8 * Slice) = (((Set[Index].Size * 1024 / Banks) >> 6) << 16) | (Set[Index].Priority << 4) | (Set[Index].Fixed << 3) | Set[Index].Mode;
    MemoryFence ();
    CACHE_REG (0x21000 + 8 * Slice) = Set[Index].Reserved;
    MemoryFence ();
    CACHE_REG (0x21100 + 4 * Slice) = Set[Index].Bonus;
    MemoryFence ();
    WriteId |= (Set[Index].WriteId ? 1U : 0U) << Slice;
    CACHE_REG (0x21F20) = WriteId;
    MemoryFence ();
    CACHE_REG (0x21F2C) = WriteId;
    MemoryFence ();
    CACHE_REG (0x21F00) = 0;
    MemoryFence ();
    for (Reg = 0; Reg < ARRAY_SIZE (Bit); Reg++) {
      Value = CACHE_REG (Bit[Reg]) & ~(1U << Slice);
      if ((Bit[Reg] == 0x21F1C) && Set[Index].OneWay) {
        Value |= 1U << Slice;
      }

      CACHE_REG (Bit[Reg]) = Value;
      MemoryFence ();
    }

    if (Set[Index].On) {
      CACHE_REG (Slice << 12) = 3;
      MemoryFence ();
      CACHE_REG (Slice << 12) = 2;
      MemoryFence ();
      Done = 0;
      for (Try = 0; (Try < 100) && ((Done & BIT4) == 0); Try++) {        // taken?
        Done = CACHE_REG ((Slice << 12) + 4);
        MicroSecondDelay (1);
      }

      for (Try = 0; ((Done & BIT4) != 0) && (Try < 100) && ((Done & BIT1) != 0); Try++) {
        Done = CACHE_REG ((Slice << 12) + 4);
        MicroSecondDelay (1);
      }

      if ((Done & (BIT4 | BIT1)) == BIT4) {
        Note[3] |= 1U << Slice;
      }

      CACHE_REG ((Slice << 12) + 8) = 1;
      MemoryFence ();
    }
  }

  Note[4] = CACHE_REG (0x21F1C);          // 60000000 when all is well
  Note[5] = CACHE_REG (0x21F30);
  Note[1] = 3;                            // through
  WriteBackDataCacheRange ((VOID *)Note, 32);
}
#endif

#ifdef F6_WPSS
/**
  One context bank without translation (addresses pass unchanged) and one stream entry that leads to it: the same registers, values and order
  as in the phone's own HALIOMMUDxe (0x16e8 attach, 0x2098 domain of type 0), which does this for USB.
  Different from there: the accesses are marked as shared with the processors (SMMU_PASS), as the device tree asks
  (dma-coherent). Measured: this does not cure the firmware stop whalRxMpduPop, which has another cause.
  Share: OWN_BANK, or the bank of another stream that this one uses as well; nothing of the bank is written then.
  Returns the bank, NO_BANK if the stream has none.
**/
#define OWN_BANK  0xFFFFFFFEU
#define NO_BANK   MAX_UINT32
STATIC
UINT32
AttachStream (
  IN UINT32  Stream,
  IN UINT32  Mask,
  IN UINT64  NoteAt,
  IN UINT32  Share
  )
{
  volatile SMMU_RESULT  *Note;
  UINT32                Id1;
  UINT32                Page;
  UINT32                Entries;
  UINT32                Banks;
  UINT32                Entry;
  UINT32                Bank;
  UINT32                Index;
  UINT32                Value;
  UINT32                Type;
  UINT32                Base;

  Note         = (volatile SMMU_RESULT *)(UINTN)NoteAt;
  Entries      = SMMU_REG (SMMU_ID0) & 0xFF;
  Id1          = SMMU_REG (SMMU_ID1);
  Banks        = Id1 & 0xFF;
  Page         = 0x1000;
  Entry        = MAX_UINT32;
  Bank         = MAX_UINT32;
  Note->Magic  = SMMU_MAGIC;
  Note->Result = 2;
  if (((Id1 & BIT31) != 0) || (Entries == 0) || (Banks == 0)) {           // 64 KB pages: not this chip
    goto Done;
  }

  for (Index = 0; Index < Entries; Index++) {
    Value = SMMU_REG (SMMU_SMR (Index));
    if ((Value & BIT31) == 0) {
      if (Entry == MAX_UINT32) {
        Entry = Index;
      }
    } else if ((((Value & 0x7FFF) ^ Stream) & ~(((Value >> 16) & 0x7FFF) | Mask) & 0x7FFF) == 0) {
      Entry        = Index;                                               // two entries for one stream would be a fault
      Bank         = SMMU_REG (SMMU_S2CR (Index)) & 0xFF;
      Note->Result = 1;
      goto Done;
    }
  }

  if (Entry == MAX_UINT32) {
    Note->Result = 4;
    goto Done;
  }

  if (Share != OWN_BANK) {
    Bank = (Share < Banks) ? Share : MAX_UINT32;                          // the other stream got none: this one gets none either
  }

  for (Index = 0; (Index < Banks) && (Share == OWN_BANK); Index++) {
    Value = SMMU_REG (Page + 4 * Index);                                  // CBAR
    Type  = (Value >> 16) & 3;
    if ((Type == 0) || (Type == 2) || ((Type == 1) && ((Value & 0xFF) == 0xFF))) {
      Bank = Index;
      break;
    }
  }

  if (Bank == MAX_UINT32) {
    Note->Result = 3;
    goto Done;
  }

  Base = (Page << (((Id1 >> 28) & 7) + 1)) + Page * Bank;
  if (Share == OWN_BANK) {
    SMMU_REG (Page + 4 * Bank)          = (Value & 0xFFFC0F00) | 0x1F000;
    SMMU_REG (Page + 0x800 + 4 * Bank) |= 1;                              // CBA2R: 64 bit registers
    SMMU_REG (Base + 0x00)  = SMMU_PASS;                                  // SCTLR
    SMMU_REG (Base + 0x20)  = 0;                                          // TTBR0
    SMMU_REG (Base + 0x24)  = 0;
    SMMU_REG (Base + 0x28)  = 0;                                          // TTBR1
    SMMU_REG (Base + 0x2C)  = 0;
    SMMU_REG (Base + 0x38)  = 0;                                          // MAIR0, MAIR1
    SMMU_REG (Base + 0x3C)  = 0;
    SMMU_REG (Base + 0x30)  = 0;                                          // TCR, TCR2
    SMMU_REG (Base + 0x10)  = 0;
    MemoryFence ();
  }

  SMMU_REG (SMMU_SMR (Entry))  = BIT31 | (Mask << 16) | Stream;
  SMMU_REG (SMMU_S2CR (Entry)) = Bank;
  MemoryFence ();
  Note->Smr    = SMMU_REG (SMMU_SMR (Entry));
  Note->S2cr   = SMMU_REG (SMMU_S2CR (Entry));
  Note->Cbar   = SMMU_REG (Page + 4 * Bank);
  Note->Sctlr  = SMMU_REG (Base);
  Note->Result = ((Note->Smr == (BIT31 | (Mask << 16) | Stream)) && ((Note->S2cr & 0x300FF) == Bank)) ? 0 : 5;

Done:
  Note->Entry = Entry;
  Note->Bank  = Bank;
  WriteBackDataCacheRange ((VOID *)Note, sizeof (*Note));
  DEBUG ((DEBUG_WARN, "F6Adsp: stream %x, result %u, entry %u, bank %u\n", Stream, Note->Result, Entry, Bank));
  return (Note->Result <= 1) ? Bank : NO_BANK;
}

STATIC
BOOLEAN
PinAccess (
  IN     UINT32   Channel,
  IN     UINT32   Offset,
  IN     BOOLEAN  Write,
  IN OUT UINT32   *Value
  )
{
  UINT32   Base;
  UINT32   Status;
  UINTN    Try;
  EFI_TPL  OldTpl;

  Base   = Write ? SPMI_WRITE + 0x1000 * Channel : SPMI_READ + 0x20 * Channel;
  Status = 0;
  OldTpl = gBS->RaiseTPL (TPL_HIGH_LEVEL);                                // one command at a time: the firmware's own driver uses the bus too
  if (Write) {
    SPMI_REG (Base + 0x10) = *Value;
  }

  MemoryFence ();
  SPMI_REG (Base) = (Write ? 0 : BIT27) | (Offset << 4);                  // one byte
  for (Try = 0; (Try < 1000) && ((Status & 0xF) == 0); Try++) {
    MicroSecondDelay (1);
    Status = SPMI_REG (Base + 8);
  }

  if (!Write && ((Status & 0xF) == 1)) {
    *Value = SPMI_REG (Base + 0x18) & 0xFF;
  }

  gBS->RestoreTPL (OldTpl);
  return (BOOLEAN)((Status & 0xF) == 1);
}

/**
  Switches the 32.768 kHz clock output of the power chip pmk8550 on, GPIO 3, as Android's device tree does it
  ("alt_sleep_clk_default": func1, output, no pull, power source 0). The Wi-Fi radio takes its time from this clock; without
  it the radio's scheduler stands still, frames never end and the Wi-Fi firmware stops (measured 2026-12-25).
  Has to run before the Wi-Fi processor starts. Nothing is written unless it is the expected kind of pin and ours.
**/
STATIC
BOOLEAN
SleepClockOn (
  VOID
  )
{
  STATIC CONST UINT8  Set[][2] = { { 0x42, 0x05 }, { 0x44, 0x02 }, { 0x40, 0x01 } };   // pull, function, direction
  UINT32              Count;
  UINT32              Channel;
  UINT32              Value;
  UINTN               Index;

  if ((SPMI_REG (0) >> 28) != 7) {
    return FALSE;
  }

  Count = SPMI_REG (4) & 0x7FF;
  if (Count > 1024) {
    Count = 1024;
  }

  for (Channel = 0; Channel < Count; Channel++) {
    Value = SPMI_REG (0x2000 + 4 * Channel);
    if ((Value != 0) && (((Value >> 8) & 0xFFF) == CLOCK_PIN) && ((SPMI_REG (SPMI_OWNER + 4 * Channel) & 7) == 0)) {
      break;
    }
  }

  if ((Channel == Count) ||
      !PinAccess (Channel, 0x04, FALSE, &Value) || (Value != 0x10) ||     // kind: GPIO
      !PinAccess (Channel, 0x05, FALSE, &Value) || (Value != 0x12) ||
      !PinAccess (Channel, 0x41, FALSE, &Value) || (Value != 0)    ||     // power source as in the device tree
      !PinAccess (Channel, 0x46, FALSE, &Value) || (Value != 0x80)) {     // pin in use
    return FALSE;
  }

  for (Index = 0; Index < ARRAY_SIZE (Set); Index++) {
    Value = Set[Index][1];
    if (!PinAccess (Channel, Set[Index][0], TRUE, &Value) ||
        !PinAccess (Channel, Set[Index][0], FALSE, &Value) || (Value != Set[Index][1])) {
      return FALSE;
    }
  }

  return TRUE;
}
#endif

#ifdef F6_BT
#define TLMM_PIN(n)   (*(volatile UINT32 *)(UINTN)(0x0F100000ULL + 0x1000ULL * (n)))
#define TLMM_LEVEL(n) (*(volatile UINT32 *)(UINTN)(0x0F100004ULL + 0x1000ULL * (n)))
#define BT_EN_PIN     156                 // on switch of the Bluetooth half of the wcn6750
#define EGPIO_THERE   BIT11               // the pin can belong to the audio side
#define EGPIO_OURS    BIT12               // 1 = it belongs to the processors

/**
  Takes over the on switch of the Bluetooth chip as Android does at its start ("bt_en_sleep": gpio, pull down, output low; the
  pin driver sets the ownership bit). Qualcomm's Windows pin driver does not know that bit: without it, it would switch nothing.
**/
STATIC
BOOLEAN
BluetoothSwitchReady (
  VOID
  )
{
  if ((TLMM_PIN (BT_EN_PIN) & EGPIO_THERE) == 0) {
    return FALSE;
  }

  TLMM_LEVEL (BT_EN_PIN) = 0;                                       // low before it becomes an output
  MemoryFence ();
  TLMM_PIN (BT_EN_PIN) = EGPIO_THERE | EGPIO_OURS | BIT9 | 1;       // output, function 0, weakest drive, pull down
  MemoryFence ();
  return ((TLMM_PIN (BT_EN_PIN) & (EGPIO_OURS | BIT9 | 0x3F)) == (EGPIO_OURS | BIT9 | 1)) && ((TLMM_LEVEL (BT_EN_PIN) & 2) == 0);
}
#endif

STATIC
VOID
EFIAPI
StartAdsp (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  volatile ADSP_RESULT  *Result;
  PIL_PROTOCOL          *Pil;
  EFI_STATUS            Status;
  UINT64                Start;
 #ifdef F6_WPSS
  volatile ADSP_RESULT  *Wpss;
 #endif
 #ifdef F6_SENS
  UINT32                Bank1;
  UINT32                Bank2;
 #endif

  gBS->CloseEvent (Event);                // once, also when a boot option fails and the next one is tried

  Result               = (volatile ADSP_RESULT *)(UINTN)RESULT_BASE;
  Result->Status       = 0;
  Result->MicroSeconds = 0;
  Result->Step         = 1;
  Result->Magic        = RESULT_MAGIC;

 #ifdef F6_LLCC
  CacheSetup ();                          // before the audio processor starts, as in Android
 #endif
  Status = gBS->LocateProtocol (&mPilProtocolGuid, NULL, (VOID **)&Pil);
  if (!EFI_ERROR (Status)) {
    Result->Step = 2;
    Status       = PublishPartition (L"modem_a");
  }

  if (!EFI_ERROR (Status)) {
    Result->Step = 3;
    WriteBackDataCacheRange ((VOID *)Result, sizeof (*Result));
    Start                = GetTimeInNanoSecond (GetPerformanceCounter ());
    Status               = Pil->ProcessImage (L"FULL_ADSP");
    Result->MicroSeconds = (GetTimeInNanoSecond (GetPerformanceCounter ()) - Start) / 1000;
    Result->Step         = 4;
  }

  Result->Status = Status;
  WriteBackDataCacheRange ((VOID *)Result, sizeof (*Result));
  DEBUG ((DEBUG_WARN, "F6Adsp: %r\n", Status));

 #ifdef F6_WPSS
  Wpss               = (volatile ADSP_RESULT *)(UINTN)WPSS_BASE;
  Wpss->MicroSeconds = 0;
  Wpss->Step         = Result->Step;      // below 3: no loader or no modem_a, nothing was tried
  AttachStream (WIFI_STREAM, WIFI_MASK, SMMU_NOTE, OWN_BANK);
 #ifdef F6_SOUND
  AttachStream (SOUND_STREAM1, SOUND_MASK1, SOUND_NOTE1, OWN_BANK);
  AttachStream (SOUND_STREAM2, SOUND_MASK2, SOUND_NOTE2, OWN_BANK);
#ifdef F6_SENS
  Bank1 = AttachStream (SENS_STREAM1, SENS_MASK1, SENS_NOTE1, OWN_BANK);
  Bank2 = AttachStream (SENS_STREAM2, SENS_MASK2, SENS_NOTE2, OWN_BANK);
  AttachStream (AUDIO_STREAM1, AUDIO_MASK1, AUDIO_NOTE1, Bank1);
  AttachStream (AUDIO_STREAM2, AUDIO_MASK2, AUDIO_NOTE2, Bank2);
#endif
 #endif
  Wpss->ClockPin = SleepClockOn () ? 1 : 0;      // not inside DEBUG: a release build leaves that out
 #ifdef F6_BT
  Wpss->ClockPin |= BluetoothSwitchReady () ? 2 : 0;
 #endif
  if (Result->Step >= 3) {
    Wpss->Step = 3;
    Start              = GetTimeInNanoSecond (GetPerformanceCounter ());
    Status             = Pil->ProcessImage (L"FULL_WPSS");
    Wpss->MicroSeconds = (GetTimeInNanoSecond (GetPerformanceCounter ()) - Start) / 1000;
    Wpss->Step         = 4;
  }

  Wpss->Status = Status;
  Wpss->Magic  = WPSS_MAGIC;
  WriteBackDataCacheRange ((VOID *)Wpss, sizeof (*Wpss));
  DEBUG ((DEBUG_WARN, "F6Adsp: WPSS %r\n", Status));
 #endif
}

EFI_STATUS
EFIAPI
F6AdspEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_EVENT  Event;

  return gBS->CreateEventEx (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, StartAdsp, NULL, &gEfiEventReadyToBootGuid, &Event);
}
