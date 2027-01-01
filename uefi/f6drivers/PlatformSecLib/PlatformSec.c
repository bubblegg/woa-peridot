/** @file
  Poco F6: first own code of the firmware. Upstream's part (streams of the screen), and the search for the kind of screen, see F6Panel.h.

  Copyright (c) 2011-2012, ARM Limited. All rights reserved.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Library/PlatformSecLib.h>
#include <Library/ArmSmmuDetachLib.h>
#include <Library/BaseLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/HobLib.h>

#include "F6Panel.h"

// Written by PlatformHelper.S before anything is set up. Not zero, so that it has its place in the file itself
UINT64  gF6DeviceTree = 1;

STATIC F6_PANEL  mPanel = { 1, F6_PANEL_UNKNOWN };

// The memory unit of the cores is still off, and without it every read has to be aligned: numbers as a whole, all else byte by byte.
// "volatile" keeps the compiler from putting bytes together
#define WORD(Address)  SwapBytes32 (*(volatile UINT32 *)(UINTN)(Address))
#define BYTE(Address)  (*(volatile CHAR8 *)(UINTN)(Address))

STATIC
BOOLEAN
SameText (
  IN UINT64        Address,
  IN UINT64        End,
  IN CONST CHAR8  *Text,
  IN BOOLEAN       Whole
  )
{
  for ( ; *Text != 0; Text++, Address++) {
    if (Address >= End || BYTE (Address) != *Text) {
      return FALSE;
    }
  }

  return !Whole || (Address < End && BYTE (Address) == 0);
}

// Takes the name of the screen out of the kernel's command line
STATIC
VOID
ReadName (
  IN UINT64  Line,
  IN UINT64  End
  )
{
  STATIC CONST CHAR8  Key[] = "msm_drm.dsi_display0=";
  UINTN               n     = 0;

  while (Line < End && !SameText (Line, End, Key, FALSE)) {
    Line++;
  }

  for (Line += sizeof (Key) - 1; Line < End && n < sizeof (mPanel.Name) - 1; Line++) {
    CHAR8  c = BYTE (Line);

    if (c <= ' ' || c > '~' || c == ':') {
      break;
    }

    mPanel.Name[n++] = c;
  }
}

// Goes through the device tree of the boot loader up to /chosen, bootargs
STATIC
VOID
ReadTree (
  IN UINT64  Tree
  )
{
  UINT64   At, End, Strings;
  UINT32   Size;
  INTN     Depth  = 0;
  BOOLEAN  Chosen = FALSE;

  mPanel.DeviceTree = Tree;

  // The boot loader uses the first 2 GB of the memory only
  if ((Tree & 7) != 0 || Tree < 0x80000000ULL || Tree > 0xFF000000ULL) {
    return;
  }

  // It may have left the tree in the caches, which are off now
  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Tree, 64);
  Size = WORD (Tree + 4);
  if (WORD (Tree) != 0xD00DFEED || Size < 0x100 || Size > 0x800000) {
    return;
  }

  WriteBackInvalidateDataCacheRange ((VOID *)(UINTN)Tree, Size);
  mPanel.TreeSize = Size;
  End             = Tree + Size;
  At              = Tree + WORD (Tree + 8);
  Strings         = Tree + WORD (Tree + 12);

  while ((At & 3) == 0 && At + 12 <= End) {
    UINT32  Token = WORD (At);

    At += 4;
    if (Token == 1) {                     // a node begins: its name follows
      Chosen = Chosen || (Depth == 1 && SameText (At, End, "chosen", TRUE));
      Depth++;
      while (At < End && BYTE (At) != 0) {
        At++;
      }

      At = ALIGN_VALUE (At + 1, 4);
    } else if (Token == 2) {              // ends
      if (--Depth <= 1 && Chosen) {
        return;
      }
    } else if (Token == 3) {              // a value: length, place of its name, content
      UINT32  Length = WORD (At);
      UINT64  Name   = Strings + WORD (At + 4);

      At += 8;
      if (Length > End - At) {
        return;
      }

      if (Chosen && Depth == 2 && SameText (Name, End, "bootargs", TRUE)) {
        ReadName (At, At + Length);
        return;
      }

      At = ALIGN_VALUE (At + Length, 4);
    } else if (Token != 4) {              // 4 = empty place, 9 = end
      return;
    }
  }
}

STATIC
VOID
FindPanel (VOID)
{
  STATIC CONST CHAR8  Names[][16] = F6_PANEL_NAMES;
  UINT64              End         = (UINTN)&mPanel.Name[sizeof (mPanel.Name)];

  ReadTree (*(volatile UINT64 *)&gF6DeviceTree);

  for (UINT32 i = 0; i < ARRAY_SIZE (Names); i++) {
    for (UINTN k = 0; mPanel.Name[k] != 0; k++) {
      if (SameText ((UINTN)&mPanel.Name[k], End, Names[i], FALSE)) {
        mPanel.Panel = i;
        return;
      }
    }
  }
}

VOID
PlatformInitialize ()
{
  // Set MDP SIDs
  CONST UINT16 MdpStreams[] = { 0x1C00, 0x1C01, 0x1C04, 0x1C06 };

  // First of all: InitializeMemory () comes next and uses the memory the tree lies in
  FindPanel ();

  // Detach IOMMU Domains
  ArmSmmuDetach (MdpStreams, ARRAY_SIZE (MdpStreams));
}

// Runs when the HOB list is there
RETURN_STATUS
EFIAPI
F6PanelConstructor (VOID)
{
  STATIC EFI_GUID  Guid = F6_PANEL_GUID;

  BuildGuidDataHob (&Guid, &mPanel, sizeof (mPanel));

  return RETURN_SUCCESS;
}
