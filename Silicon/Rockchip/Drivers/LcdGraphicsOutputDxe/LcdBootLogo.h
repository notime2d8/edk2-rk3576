// SPDX-License-Identifier: BSD-2-Clause-Patent
#ifndef LCD_BOOT_LOGO_H_
#define LCD_BOOT_LOGO_H_

#include <IndustryStandard/Acpi65.h>
#include <Protocol/GraphicsOutput.h>

typedef struct {
  EFI_ACPI_6_5_BOOT_GRAPHICS_RESOURCE_TABLE  Original;
  VOID                                      *Bitmap;
} LCD_BOOT_LOGO;

VOID
LcdDrawNativeBootLogo (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop,
  IN  UINT16                        Rotation,
  IN  UINT8                         Scale,
  OUT LCD_BOOT_LOGO                  *Logo
  );

VOID
LcdRestoreBootLogo (
  IN OUT LCD_BOOT_LOGO  *Logo
  );

#endif
