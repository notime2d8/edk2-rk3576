/** @file

  Copyright (c) 2023, Mario Bălănică <mariobalanica02@gmail.com>

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#ifndef _ROCKCHIP_I2C_MASTER_PROTOCOL_H_
#define _ROCKCHIP_I2C_MASTER_PROTOCOL_H_

#include <Uefi/UefiBaseType.h>

#define ROCKCHIP_I2C_MASTER_PROTOCOL_GUID \
  { 0x7b4af789, 0x43d2, 0x44a5, { 0xa0, 0xb3, 0x3f, 0xa5, 0xde, 0xd7, 0xa1, 0x27 } }

typedef struct {
  UINT8    Bus;
  //
  // The hardware spinlock that I2cDxe takes for each request on this bus at
  // runtime (PcdI2cRuntimeHwLockAddress), or 0: none, or it failed the test
  // at boot.  ACPI code that drives the controller must take it too, and must
  // be hidden when this is 0.  A write of a user number takes a free lock and
  // is ignored by a held one; 0 frees it.
  //
  UINTN    RuntimeHwLock;
} ROCKCHIP_I2C_MASTER_PROTOCOL;

#define ROCKCHIP_I2C_HWLOCK_FIRMWARE  1
#define ROCKCHIP_I2C_HWLOCK_ACPI      2
#define ROCKCHIP_I2C_HWLOCK_MASK      0xF

extern EFI_GUID  gRockchipI2cMasterProtocolGuid;

#endif // _ROCKCHIP_I2C_MASTER_PROTOCOL_H_
