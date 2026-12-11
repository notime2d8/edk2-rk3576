// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/ArmScmiClock2Protocol.h>
#include <Protocol/I2cMaster.h>
#include <Protocol/RockchipI2cMasterProtocol.h>
#include <Protocol/Smbios.h>
#include <ScmiDefinitions.h>

#define RK806_POWER_EN0      0x00
#define RK806_BUCK1_ON_VSEL  0x1A
#define RK806_BUCK3_ON_VSEL  0x1C
#define RK806_CHIP_NAME      0x5A

typedef struct {
  CONST CHAR16  *Name;
  UINT32        ClockId;
  UINT8         Selector;
  UINT8         EnableBit;
} CPU_RAIL;

STATIC CONST CPU_RAIL  mRails[] = {
  { L"Cortex-A72 / RK806 BUCK1", SCMI_ARMCLK_B, RK806_BUCK1_ON_VSEL, BIT0 },
  { L"Cortex-A53 / RK806 BUCK3", SCMI_ARMCLK_L, RK806_BUCK3_ON_VSEL, BIT2 },
};

STATIC
BOOLEAN
IsVitaPro (
  VOID
  )
{
  EFI_SMBIOS_PROTOCOL        *Smbios;
  EFI_SMBIOS_HANDLE          Handle;
  EFI_SMBIOS_TYPE            Type;
  EFI_SMBIOS_TABLE_HEADER    *Record;
  CONST SMBIOS_TABLE_TYPE1   *System;
  CONST CHAR8                *Product;
  UINTN                      Index;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiSmbiosProtocolGuid, NULL, (VOID **)&Smbios))) {
    return FALSE;
  }

  Handle = SMBIOS_HANDLE_PI_RESERVED;
  Type   = EFI_SMBIOS_TYPE_SYSTEM_INFORMATION;
  if (EFI_ERROR (Smbios->GetNext (Smbios, &Handle, &Type, &Record, NULL)) ||
      (Record->Length <= OFFSET_OF (SMBIOS_TABLE_TYPE1, ProductName)))
  {
    return FALSE;
  }

  System = (CONST SMBIOS_TABLE_TYPE1 *)Record;
  if (System->ProductName == 0) {
    return FALSE;
  }

  Product = (CONST CHAR8 *)Record + Record->Length;
  for (Index = 1; Index < System->ProductName; Index++) {
    if (*Product == '\0') {
      return FALSE;
    }

    Product += AsciiStrSize (Product);
  }

  return AsciiStrCmp (Product, "RG Vita Pro") == 0;
}

STATIC
EFI_I2C_MASTER_PROTOCOL *
FindPmicBus (
  VOID
  )
{
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Index;
  EFI_I2C_MASTER_PROTOCOL       *Master;
  ROCKCHIP_I2C_MASTER_PROTOCOL  *Rockchip;

  if (EFI_ERROR (gBS->LocateHandleBuffer (
                        ByProtocol, &gRockchipI2cMasterProtocolGuid, NULL, &Count, &Handles
                        ))) {
    return NULL;
  }

  Master = NULL;
  for (Index = 0; Index < Count; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (
                          Handles[Index], &gRockchipI2cMasterProtocolGuid, (VOID **)&Rockchip
                          )) &&
        (Rockchip->Bus == FixedPcdGet8 (PcdRk806I2cBus)) &&
        !EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiI2cMasterProtocolGuid, (VOID **)&Master))) {
      break;
    }
  }

  FreePool (Handles);
  return Master;
}

STATIC
EFI_STATUS
ReadPmicRegister (
  IN  EFI_I2C_MASTER_PROTOCOL  *Master,
  IN  UINT8                    Register,
  OUT UINT8                    *Value,
  IN  UINTN                    Length
  )
{
  EFI_STATUS  Status;

  // The address byte selects the register for the repeated-start read.
  // There is no transfer that supplies register data to the PMIC.
  struct {
    UINTN                OperationCount;
    EFI_I2C_OPERATION    Operation[2];
  } Request = { 2, { { 0, 1, &Register }, { I2C_FLAG_READ, Length, Value } } };

  Status = Master->StartRequest (
                     Master, FixedPcdGet8 (PcdRk806I2cAddress),
                     (EFI_I2C_REQUEST_PACKET *)&Request, NULL, NULL
                     );
  if (!EFI_ERROR (Status) && (Request.Operation[1].LengthInBytes != Length)) {
    return EFI_DEVICE_ERROR;
  }

  return Status;
}

STATIC
VOID
PrintRail (
  IN CONST CPU_RAIL           *Rail,
  IN EFI_I2C_MASTER_PROTOCOL  *Master OPTIONAL,
  IN SCMI_CLOCK2_PROTOCOL     *Clock OPTIONAL,
  IN UINT8                    Enable
  )
{
  EFI_STATUS  Status;
  UINT64      Rate;
  UINT8       Selector;

  Print (L"%s\r\n", Rail->Name);
  if (Clock != NULL) {
    Status = Clock->RateGet (Clock, Rail->ClockId, &Rate);
    if (EFI_ERROR (Status)) {
      Print (L"  SCMI clock read failed: %r\r\n", Status);
    } else {
      Print (L"  SCMI-reported clock: %lu Hz\r\n", Rate);
    }
  }

  if (Master == NULL) {
    return;
  }

  Status = ReadPmicRegister (Master, Rail->Selector, &Selector, 1);
  if (EFI_ERROR (Status)) {
    Print (L"  RK806 voltage selector read failed: %r\r\n", Status);
  } else if (Selector > 159) {
    Print (L"  RK806 selector 0x%02x is outside the CPU voltage range\r\n", Selector);
  } else {
    Print (
      L"  RK806 setting: %u uV, selector 0x%02x, %s\r\n",
      500000U + 6250U * Selector,
      Selector,
      (Enable & Rail->EnableBit) != 0 ? L"enabled" : L"disabled"
      );
  }
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_I2C_MASTER_PROTOCOL  *Master;
  SCMI_CLOCK2_PROTOCOL    *Clock;
  UINT8                   Chip[2];
  UINT8                   Enable;
  UINTN                   Index;

  if (!IsVitaPro ()) {
    Print (L"VitaCpuProbe requires RG Vita Pro firmware.\r\n");
    return EFI_UNSUPPORTED;
  }

  Clock = NULL;
  Enable = 0;
  if (EFI_ERROR (gBS->LocateProtocol (&gArmScmiClock2ProtocolGuid, NULL, (VOID **)&Clock))) {
    Print (L"SCMI clock protocol unavailable.\r\n");
  }

  Master = FindPmicBus ();
  if ((Master == NULL) ||
      EFI_ERROR (ReadPmicRegister (Master, RK806_CHIP_NAME, Chip, sizeof (Chip))) ||
      (Chip[0] != 0x80) || ((Chip[1] & 0xF0) != 0x60) ||
      EFI_ERROR (ReadPmicRegister (Master, RK806_POWER_EN0, &Enable, 1))) {
    Print (L"RK806 identification or enable register unavailable on I2C1.\r\n");
    Master = NULL;
  }

  for (Index = 0; Index < ARRAY_SIZE (mRails); Index++) {
    PrintRail (&mRails[Index], Master, Clock, Enable);
  }

  Print (L"Read-only snapshot. RK806 settings do not measure physical rail voltage.\r\n");
  return ((Master != NULL) || (Clock != NULL)) ? EFI_SUCCESS : EFI_NOT_FOUND;
}
