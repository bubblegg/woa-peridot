/** @file
  Poco F6: fills in two entries of the DSDT, as upstream does for its other chips (see KailuaPkg/Library/AcpiTableUpdateLib).

  SOSI is the address of the chip data block ("socinfo", shared memory item 137). Qualcomm's Windows drivers for the memory units and for the
  graphics search the DSDT for this name to learn the chip family. Only names that somebody reads here are filled in.
  PNLT is the kind of screen, see PlatformSecLib/F6Panel.h. It stays at "unknown" when the boot loader did not name one we know.
**/

#include <Library/AcpiTableUpdateLib.h>
#include <Library/AslUpdateLib.h>
#include <Library/HobLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/EFISmem.h>

#include "../PlatformSecLib/F6Panel.h"

#define SMEM_CHIP_DATA      137
#define CHIP_DATA_MIN_SIZE  0xB8

STATIC
UINT64
FindChipData (VOID)
{
  EFI_STATUS          Status;
  EFI_SMEM_PROTOCOL  *Smem;
  UINT32              Size  = 0;
  VOID               *Block = NULL;

  Status = gBS->LocateProtocol (&gEfiSMEMProtocolGuid, NULL, (VOID **)&Smem);
  if (EFI_ERROR (Status)) {
    return 0;
  }

  Status = Smem->GetFunc (SMEM_CHIP_DATA, &Size, &Block);
  if (EFI_ERROR (Status) || Size < CHIP_DATA_MIN_SIZE) {
    return 0;
  }

  return (UINT64)(UINTN)Block;
}

VOID
UpdateAcpiTables ()
{
  STATIC EFI_GUID              PanelGuid = F6_PANEL_GUID;
  EFI_STATUS                   Status;
  EFI_ACPI_DESCRIPTION_HEADER *Dsdt;
  UINTN                        Handle;
  UINT64                       Sosi    = FindChipData ();
  UINT64                       Panel   = F6_PANEL_UNKNOWN;
  VOID                        *Hob     = GetFirstGuidHob (&PanelGuid);
  BOOLEAN                      Changed = FALSE;

  if (Hob != NULL) {
    Panel = ((F6_PANEL *)GET_GUID_HOB_DATA (Hob))->Panel;
  }

  Status = LocateTableBySignature (EFI_ACPI_3_0_DIFFERENTIATED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE, &Dsdt, &Handle);
  if (EFI_ERROR (Status)) {
    return;
  }

  if (Sosi != 0) {
    Status  = AslUpdateName (Dsdt, SIGNATURE_32 ('S', 'O', 'S', 'I'), &Sosi, sizeof (Sosi));
    Changed = !EFI_ERROR (Status);
  }

  Status  = AslUpdateName (Dsdt, SIGNATURE_32 ('P', 'N', 'L', 'T'), &Panel, sizeof (Panel));
  Changed = Changed || !EFI_ERROR (Status);

  if (!Changed) {
    FreePool (Dsdt);
    return;
  }

  ReinstallTable (Dsdt, &Handle);
}
