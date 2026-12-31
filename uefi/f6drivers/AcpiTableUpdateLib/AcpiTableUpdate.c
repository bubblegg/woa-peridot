/** @file
  Poco F6: fills in the entry SOSI of the DSDT, as upstream does for its other chips (see KailuaPkg/Library/AcpiTableUpdateLib).

  SOSI is the address of the chip data block ("socinfo", shared memory item 137). Qualcomm's Windows drivers for the memory units and for the
  graphics search the DSDT for this name to learn the chip family. Only names that somebody reads here are filled in.
**/

#include <Library/AcpiTableUpdateLib.h>
#include <Library/AslUpdateLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>

#include <Protocol/EFISmem.h>

#define SMEM_CHIP_DATA      137
#define CHIP_DATA_MIN_SIZE  0xB8

VOID
UpdateAcpiTables ()
{
  EFI_STATUS                   Status;
  EFI_SMEM_PROTOCOL           *Smem;
  EFI_ACPI_DESCRIPTION_HEADER *Dsdt;
  UINTN                        Handle;
  UINT32                       Size  = 0;
  VOID                        *Block = NULL;
  UINT64                       Sosi;

  Status = gBS->LocateProtocol (&gEfiSMEMProtocolGuid, NULL, (VOID **)&Smem);
  if (EFI_ERROR (Status)) {
    return;
  }

  Status = Smem->GetFunc (SMEM_CHIP_DATA, &Size, &Block);
  if (EFI_ERROR (Status) || Block == NULL || Size < CHIP_DATA_MIN_SIZE) {
    return;
  }

  Status = LocateTableBySignature (EFI_ACPI_3_0_DIFFERENTIATED_SYSTEM_DESCRIPTION_TABLE_SIGNATURE, &Dsdt, &Handle);
  if (EFI_ERROR (Status)) {
    return;
  }

  Sosi   = (UINT64)(UINTN)Block;
  Status = AslUpdateName (Dsdt, SIGNATURE_32 ('S', 'O', 'S', 'I'), &Sosi, sizeof (Sosi));
  if (EFI_ERROR (Status)) {
    FreePool (Dsdt);
    return;
  }

  ReinstallTable (Dsdt, &Handle);
}
