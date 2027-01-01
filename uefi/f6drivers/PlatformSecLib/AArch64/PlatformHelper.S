//
// Poco F6: keeps x0, the address of the device tree that the boot loader gives to the kernel it starts.
// The caches are off or about to be thrown away here (SecEntry), so the value is written through to the memory.
// SPDX-License-Identifier: BSD-2-Clause-Patent
//

#include <AsmMacroLib.h>

ASM_FUNC (PlatformAssemblyInitialize)
  adrp  x1, ASM_PFX (gF6DeviceTree)
  add   x1, x1, :lo12:ASM_PFX (gF6DeviceTree)
  str   x0, [x1]
  dc    civac, x1
  dsb   sy
  ret
