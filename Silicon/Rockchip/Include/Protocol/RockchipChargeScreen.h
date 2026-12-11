/** @file
 *
 *  A board's off-mode charge screen, as Android has one: started by a
 *  charger being plugged in rather than by the power button, the board
 *  shows the battery and charges, and starts the OS only when the power
 *  button is held.  The boot manager (PlatformBootManagerLib) calls Run
 *  once, early in BDS, at TPL_APPLICATION with the screen's GOP installed;
 *  a board without the protocol boots as before.
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#ifndef ROCKCHIP_CHARGE_SCREEN_H_
#define ROCKCHIP_CHARGE_SCREEN_H_

#define ROCKCHIP_CHARGE_SCREEN_PROTOCOL_GUID \
  { 0x8e7c55a1, 0x2f6d, 0x4c3b, { 0xa0, 0x94, 0x5d, 0x13, 0xe2, 0x7b, 0x60, 0x4f } }

typedef struct _ROCKCHIP_CHARGE_SCREEN_PROTOCOL ROCKCHIP_CHARGE_SCREEN_PROTOCOL;

/**
  Decide whether this start is a charge-only start and, if it is, run the
  charge screen.  Returns when the OS is to start; powers the board off
  itself when the charger is taken away.
**/
typedef
VOID
(EFIAPI *ROCKCHIP_CHARGE_SCREEN_RUN)(
  IN ROCKCHIP_CHARGE_SCREEN_PROTOCOL  *This
  );

struct _ROCKCHIP_CHARGE_SCREEN_PROTOCOL {
  ROCKCHIP_CHARGE_SCREEN_RUN    Run;
};

extern EFI_GUID  gRockchipChargeScreenProtocolGuid;

#endif
