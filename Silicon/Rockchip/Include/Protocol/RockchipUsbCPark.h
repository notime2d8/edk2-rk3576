// SPDX-License-Identifier: BSD-2-Clause-Patent

#ifndef ROCKCHIP_USB_C_PARK_H
#define ROCKCHIP_USB_C_PARK_H

typedef struct {
  // Both callbacks run before boot services end. Test the sink state
  // without changing VBUS, then hand off the fixed CC mapping to Windows.
  BOOLEAN (EFIAPI *CanPark)(VOID);
  BOOLEAN (EFIAPI *Handoff)(BOOLEAN Flipped);
} ROCKCHIP_USB_C_PARK_PROTOCOL;

extern EFI_GUID  gRockchipUsbCParkProtocolGuid;

#endif
