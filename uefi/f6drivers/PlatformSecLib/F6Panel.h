/** @file
  Poco F6: the kind of screen in this phone. Xiaomi built in three, which need different commands and timings. The boot loader has recognized the
  one at hand and names it to the kernel it starts (here: to us) in the device tree: /chosen, bootargs, "msm_drm.dsi_display0=qcom,mdss_dsi_n16t_..._dsc_vid:".

  PlatformSecLib      reads the name right at the start, before this firmware uses the memory for itself, and keeps it as a HOB
  AcpiTableUpdateLib  writes the number into \_SB.PNLT; the graphics chip's entry hands out the description that belongs to it (make_ssdt.py)
  F6ScreenDxe         keeps all of it in the variable F6Panel, to look it up in Windows
**/

#ifndef F6_PANEL_H_
#define F6_PANEL_H_

// The number is the place in this list. make_ssdt.py takes the order of the descriptions from here
#define F6_PANEL_NAMES    { "n16t_36_0f_0b", "n16t_42_02_0a", "n16t_42_0a_0c" }
#define F6_PANEL_UNKNOWN  0xFF            // the graphics chip is then hidden from Windows, which keeps the boot loader's picture

#define F6_PANEL_GUID     { 0xe64bc26b, 0x3b0a, 0x4c5e, { 0x9a, 0x51, 0xf6, 0xa0, 0xc3, 0xe1, 0xd8, 0x28 } }

typedef struct {
  UINT32    Version;                      // 1
  UINT32    Panel;                        // place in F6_PANEL_NAMES or F6_PANEL_UNKNOWN
  UINT64    DeviceTree;                   // where the boot loader put the device tree (register x0)
  UINT32    TreeSize;                     // 0 = no device tree there
  UINT32    Reserved;
  CHAR8     Name[64];                     // what the boot loader calls the screen; empty = not in the device tree
} F6_PANEL;

#endif
