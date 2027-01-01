/** @file
  Poco F6 (peridot): tells Qualcomm's graphics driver in Windows about the picture that is already on the screen.

  On Qualcomm's own firmware their DisplayDxe writes the variable UEFIDisplayInfo; we do not use that driver, the boot loader's picture just goes
  on running. The graphics driver reads it when it starts: address and form of the picture (it takes it over and shows its crash screen there) and
  how the memory chips are laid out (register 0xAE00144 is made from it). The form of the block was read out of both drivers.
  The variable only lives until the phone goes off.
**/

#include <Uefi.h>
#include <Library/HobLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include "../../Library/PlatformSecLib/F6Panel.h"

#define PICTURE_BASE  0xE3940000ULL      // device tree: cont_splash_region
#define PICTURE_SIZE  0x2B00000

typedef struct {
  UINT32    Version;                     // 00
  UINT32    Reserved1[3];
  UINT32    Base;                        // 10
  UINT32    Size;                        // 14
  UINT32    BitsPerPixel;                // 18
  UINT32    Width;                       // 1C
  UINT32    Height;                      // 20
  UINT32    LineLength;                  // 24
  UINT32    Reserved2;
  UINT32    Active;                      // 2C
  UINT32    Brightness;                  // 30, 1 - 100
  UINT32    Reserved3;
  UINT32    HighestBankBit;              // 38
  UINT32    Protected[4];                // 3C, memory only the secure side may read: none
  UINT32    MemoryChannels;              // 4C
  UINT32    Reserved4[10];
} DISPLAY_INFO;

STATIC_ASSERT (sizeof (DISPLAY_INFO) == 0x78, "form of UEFIDisplayInfo");

STATIC EFI_GUID  mDisplayInfoGuid = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };

EFI_STATUS
EFIAPI
F6ScreenEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  STATIC DISPLAY_INFO  Info;             // all zero
  STATIC EFI_GUID      PanelGuid = F6_PANEL_GUID;
  VOID                *Hob       = GetFirstGuidHob (&PanelGuid);

  // Which screen the phone has, only to look it up in Windows (variable with the same GUID)
  if (Hob != NULL) {
    gRT->SetVariable (L"F6Panel", &PanelGuid, EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS, sizeof (F6_PANEL), GET_GUID_HOB_DATA (Hob));
  }

  Info.Version        = 0x00AA0105;
  Info.Base           = (UINT32)PICTURE_BASE;
  Info.Size           = PICTURE_SIZE;
  Info.BitsPerPixel   = PcdGet8 (PcdFrameBufferColorDepth);
  Info.Width          = PcdGet32 (PcdFrameBufferWidth);
  Info.Height         = PcdGet32 (PcdFrameBufferHeight);
  Info.LineLength     = Info.Width * (Info.BitsPerPixel / 8);
  Info.Active         = 1;
  Info.Brightness     = 50;
  Info.HighestBankBit = 16;              // as Android for our memory (LPDDR5X)
  Info.MemoryChannels = 8;              // decides the tile layout: 8 = qcom,sde-macrotile-mode 1 (4 shuffled textures; the graphics driver ignores it since rev 53)

  return gRT->SetVariable (
                L"UEFIDisplayInfo",
                &mDisplayInfoGuid,
                EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                sizeof (Info),
                &Info
                );
}
