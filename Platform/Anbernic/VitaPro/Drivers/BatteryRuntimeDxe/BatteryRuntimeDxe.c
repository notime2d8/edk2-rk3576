// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <PiDxe.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/PcdLib.h>
#include <Library/SynchronizationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/ExitBootServicesOsNotify.h>
#include <Protocol/I2cMaster.h>
#include <Protocol/RockchipI2cMasterProtocol.h>
#include <Protocol/RockchipUsbCPark.h>

#include "../../Include/VitaBatteryTelemetry.h"
#include "../../Include/VitaUsbPower.h"
#include "../../Include/VitaUsbPort.h"

#define CW2217_ADDRESS       0x64
#define CW2217_CHIP_ID       0x00
#define CW2217_VCELL         0x02
#define CW2217_MODE          0x08
#define CW2217_MODE_ACTIVE   0
#define CW2217_TEMP          0x06
#define CW2217_CURRENT       0x0E
#define CW2217_CYCLES        0xA4
#define CW2217_STATE         0xA7
#define CW2217_READY         (BIT3 | BIT2)
// VCELL through CURRENT, read as one block: VCELL at 0, SOC at 2, TEMP at 4,
// MODE at 6 and CURRENT at 12.
#define CW2217_BLOCK_BYTES   14
// The Vita Pro sense resistor is 2 mOhm (cw,user_rsense = 2000 in its
// device tree): mA = raw * 1600 / 2000 for the CW2217.
#define CW2217_CURRENT_MUL   4
#define CW2217_CURRENT_DIV   5
// The chip ID, the ready state, cycle count and health are read on every
// this-many-th call, and after any failure.
#define CW2217_VERIFY_EVERY  30
#define SGM41542_POWER_GOOD  BIT2
#define SGM41542_CHARGE_MASK (BIT4 | BIT3)
#define SGM41542_PRECHARGE   BIT3
#define SGM41542_FAST_CHARGE BIT4
#define SGM41542_CHARGE_DONE SGM41542_CHARGE_MASK
#define USB_WATCHDOG_REFRESH_NS  10000000000ULL
#define USB_WATCHDOG_LIMIT_NS   120000000000ULL
#define USB_ATTACH_DEBOUNCE_NS     120000000ULL
#define USB_ROLE_WINDOW_NS         1000000000ULL
#define USB_I2C_BUSY_LIMIT_NS      1000000000ULL

typedef struct {
  UINTN                OperationCount;
  EFI_I2C_OPERATION    Operation[2];
} BATTERY_I2C_REQUEST;

STATIC EFI_GUID                 mTelemetryGuid = VITA_BATTERY_VARIABLE_GUID;
STATIC EFI_I2C_MASTER_PROTOCOL  *mI2c;
STATIC VOID                     *mI2cRegistration;
STATIC EFI_GET_VARIABLE         mGetVariable;
STATIC EFI_SET_VARIABLE         mSetVariable;
STATIC BOOLEAN                  mWindows;
STATIC EFI_GUID                 mUsbPortGuid = VITA_USB_PORT_VARIABLE_GUID;
STATIC VITA_USB_PORT_STATUS      mUsbStatus  = { VITA_USB_PORT_VERSION, VITA_USB_PORT_UNAVAILABLE, 0, 0, 0 };
STATIC UINT8                    mUsbBootRole;
STATIC UINT64                   mUsbAttachCounter;
STATIC BOOLEAN                  mUsbRequireUnplug;
STATIC UINT64                   mUsbLastSampleCounter;
STATIC UINT64                   mUsbWatchdogCounter;
STATIC volatile UINT32          mUsbPollBusy;
STATIC BOOLEAN                  mChargeLimitsSet;
STATIC BOOLEAN                  mChargeInputSet;

STATIC_ASSERT (sizeof (VITA_USB_PORT_STATUS) == 20, "USB port status layout");
STATIC UINT32                   mGaugeVerifyCountdown;
STATIC UINT32                   mGaugeCycles;
STATIC UINT32                   mGaugeHealth;
STATIC BOOLEAN                  mGaugeSplitReads;

STATIC_ASSERT (sizeof (VITA_BATTERY_TELEMETRY) == 16, "Battery telemetry layout");
STATIC_ASSERT (sizeof (VITA_BATTERY_TELEMETRY_V2) == 32, "Battery telemetry layout");
STATIC_ASSERT (OFFSET_OF (VITA_BATTERY_TELEMETRY_V2, Milliamps) == 16, "Battery telemetry layout");

STATIC
EFI_STATUS
ReadRegister (
  IN  UINTN  Address,
  IN  UINT8  Register,
  OUT UINT8  *Data,
  IN  UINTN  Length
  )
{
  EFI_STATUS           Status;
  BATTERY_I2C_REQUEST  Request = {
    2, { { 0, 1, &Register }, { I2C_FLAG_READ, Length, Data } }
  };

  Status = mI2c->StartRequest (mI2c, Address, (EFI_I2C_REQUEST_PACKET *)&Request, NULL, NULL);
  if (!EFI_ERROR (Status) && (Request.Operation[1].LengthInBytes != Length)) {
    return EFI_DEVICE_ERROR;
  }

  return Status;
}

STATIC
BOOLEAN
WriteUsbPowerRegister (
  IN UINTN  Address,
  IN UINT8  Register,
  IN UINT8  Value,
  IN UINTN  DataLength
  )
{
  UINT8                   Data[] = { Register, Value, 0 };
  EFI_I2C_REQUEST_PACKET  Request = { 1, { { 0, DataLength + 1, Data } } };

  return !EFI_ERROR (mI2c->StartRequest (mI2c, Address, &Request, NULL, NULL)) &&
         (Request.Operation[0].LengthInBytes == DataLength + 1);
}

STATIC
BOOLEAN
UpdateUsbPowerRegister (
  IN UINTN  Address,
  IN UINT8  Register,
  IN UINT8  Clear,
  IN UINT8  Set
  )
{
  UINT8  Value;

  return !EFI_ERROR (ReadRegister (Address, Register, &Value, 1)) &&
         WriteUsbPowerRegister (Address, Register, (Value & ~Clear) | Set, 1);
}

STATIC
EFI_STATUS
ReadUsbCc (
  OUT UINT8  *Role
  )
{
  EFI_STATUS  Status;
  UINT8       Cc;
  UINT8       Cc1;
  UINT8       Cc2;

  *Role = 0;
  Status = ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Cc, 1);
  if (EFI_ERROR (Status) || ((Cc & (HUSB311_CC_LOOKING | HUSB311_CC_AS_SINK)) != 0)) {
    return Status;
  }

  Cc1 = Cc & 3;
  Cc2 = (Cc >> 2) & 3;
  if ((Cc1 == HUSB311_CC_RD) && (Cc2 < HUSB311_CC_RD)) {
    *Role = HUSB311_ROLE_CC1;
  } else if ((Cc2 == HUSB311_CC_RD) && (Cc1 < HUSB311_CC_RD)) {
    *Role = HUSB311_ROLE_CC2;
  }

  return EFI_SUCCESS;
}

// The cell's charge voltage and current, and the watchdog off. With the
// watchdog running and nothing to kick it, the charger falls back to its
// own defaults after 40 s: 4.208 V, which leaves this 4.35 V cell about a
// tenth short of full, and 2.04 A. Only called while the port is a sink:
// sourcing VBUS turns the watchdog on again as its safety stop.
STATIC
BOOLEAN
SetChargeLimits (
  VOID
  )
{
  return UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_TIMER, SGM41542_WATCHDOG, 0) &&
         UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_VREG, SGM41542_VREG_MASK, SGM41542_VREG_4V35) &&
         UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_ICHG, SGM41542_ICHG_MASK, SGM41542_ICHG_3A) &&
         UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_TERM, SGM41542_ITERM_MASK, SGM41542_ITERM_300MA);
}

// Raise the input current limit to what a Type-C source advertises on CC:
// 1.5 A or 3 A at 5 V. The charger's own detection, which only knows the
// USB data lines, stays in force for anything else, and is never lowered.
// The input voltage limit (4.5 V) still throttles a source that sags.
// FALSE: not settled yet, ask again at the next poll.
STATIC
BOOLEAN
SetChargeInput (
  VOID
  )
{
  UINT8  Detect;
  UINT8  Cc;
  UINT8  Level;
  UINT8  Input;
  UINT8  Want;

  if (EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT_DET, &Detect, 1)) ||
      ((Detect & SGM41542_DPDM_BUSY) != 0) ||
      EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Cc, 1)) ||
      ((Cc & HUSB311_CC_LOOKING) != 0))
  {
    return FALSE;
  }

  // Not presenting Rd: nothing to read off CC. Leave the limit alone.
  if ((Cc & HUSB311_CC_AS_SINK) == 0) {
    return TRUE;
  }

  Level = MAX (Cc & 3, (Cc >> 2) & 3);
  if (Level == HUSB311_SNK_3A) {
    Want = SGM41542_IINDPM_3A;
  } else if (Level == HUSB311_SNK_1A5) {
    Want = SGM41542_IINDPM_1A5;
  } else {
    return TRUE;
  }

  if (EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT, &Input, 1))) {
    return FALSE;
  }

  if ((Input & SGM41542_IINDPM_MASK) >= Want) {
    return TRUE;
  }

  return WriteUsbPowerRegister (
           SGM41542_ADDRESS,
           SGM41542_INPUT,
           (Input & ~SGM41542_IINDPM_MASK) | Want,
           1
           );
}

// Once per charger attachment, and again after a failed write.
STATIC
VOID
MaintainCharger (
  IN BOOLEAN  Present,
  IN BOOLEAN  Sourcing
  )
{
  if (!Present || Sourcing) {
    mChargeLimitsSet = FALSE;
    mChargeInputSet  = FALSE;
    return;
  }

  if (!mChargeLimitsSet) {
    mChargeLimitsSet = SetChargeLimits ();
  }

  if (mChargeLimitsSet && !mChargeInputSet) {
    mChargeInputSet = SetChargeInput ();
  }
}

STATIC
EFI_STATUS
ReadUsbVbus (
  OUT BOOLEAN  *Present,
  OUT BOOLEAN  *Sourcing
  )
{
  EFI_STATUS  Status;
  UINT8       TcpcPower;
  UINT8       ChargerInput;
  UINT8       ChargerStatus;

  Status = ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &TcpcPower, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((TcpcPower & HUSB311_MONITOR_READY) != BIT3) {
    return EFI_DEVICE_ERROR;
  }

  Status = ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT_STATUS, &ChargerInput, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = ReadRegister (SGM41542_ADDRESS, SGM41542_STATUS, &ChargerStatus, 1);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  *Present = ((TcpcPower & HUSB311_VBUS_PRESENT) != 0) ||
             ((ChargerInput & SGM41542_VBUS_GOOD) != 0) ||
             ((ChargerStatus & SGM41542_BUS_STATE) == SGM41542_BUS_OTG);
  *Sourcing = ((TcpcPower & HUSB311_VBUS_PRESENT) != 0) &&
              ((ChargerStatus & SGM41542_BUS_STATE) == SGM41542_BUS_OTG);
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
EFIAPI
CanParkUsbPort (
  VOID
  )
{
  UINT8    Id[4];
  UINT8    RoleControl;
  UINT8    BoostControl;
  BOOLEAN  Present;
  BOOLEAN  Sourcing;

  return (mI2c != NULL) &&
         !EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ID, Id, sizeof (Id))) &&
         (Id[0] == 0x99) && (Id[1] == 0x2E) && (Id[2] == 0x11) && (Id[3] == 0x03) &&
         !EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_PART_ID, Id, 1)) &&
         ((Id[0] & SGM41542_PART_MASK) == SGM41542_PART_VALUE) &&
         !EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &RoleControl, 1)) &&
         (RoleControl == HUSB311_ROLE_RD) &&
         !EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &BoostControl, 1)) &&
         ((BoostControl & SGM41542_OTG_ENABLE) == 0) &&
         !EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) && !Present;
}

STATIC
BOOLEAN
EFIAPI
HandoffParkedUsbPort (
  IN BOOLEAN  Flipped
  )
{
  if (!CanParkUsbPort ()) {
    return FALSE;
  }

  if (mWindows) {
    if (!UpdateUsbPowerRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, HUSB311_PLUG_REVERSE,
                                 Flipped ? HUSB311_PLUG_REVERSE : 0))
    {
      return FALSE;
    }

    mUsbBootRole      = Flipped ? HUSB311_ROLE_CC2 : HUSB311_ROLE_CC1;
    mUsbStatus.BootCc = Flipped ? 2 : 1;
    mUsbAttachCounter = GetPerformanceCounter ();
    mUsbStatus.State  = VITA_USB_PORT_SINK;
  }

  return TRUE;
}

STATIC ROCKCHIP_USB_C_PARK_PROTOCOL  mUsbPark = {
  CanParkUsbPort,
  HandoffParkedUsbPort
};

STATIC
BOOLEAN
StopUsbPower (
  IN UINT32  Reason
  )
{
  mUsbAttachCounter = GetPerformanceCounter ();
  mUsbStatus.State  = VITA_USB_PORT_SINK;
  mUsbStatus.Reason = Reason;
  if (UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER,
                               SGM41542_OTG_ENABLE | SGM41542_KICK, 0) &&
      WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RD, 1))
  {
    return TRUE;
  }

  // Failed I2C writes cannot extend the hardware boost timeout.
  mUsbStatus.Reason = VITA_USB_PORT_IO_ERROR;
  return FALSE;
}

STATIC
BOOLEAN
RefreshUsbWatchdog (
  IN UINT64  Now
  )
{
  UINT8  Control;

  if (EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &Control, 1)) ||
      ((Control & SGM41542_OTG_ENABLE) == 0) ||
      !WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, Control | SGM41542_KICK, 1))
  {
    return FALSE;
  }

  mUsbWatchdogCounter = Now;
  mUsbStatus.Refreshes++;
  return TRUE;
}

STATIC
VOID
HandleUsbVbusLoss (
  VOID
  )
{
  UINT8  Fault;

  // The first read captures latched faults since the previous sample.
  if (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_FAULT, &Fault, 1))) {
    if ((Fault & SGM41542_BOOST_FAULT) != 0) {
      mUsbRequireUnplug = TRUE;
      StopUsbPower (VITA_USB_PORT_BOOST_FAULT);
      return;
    }

    if ((Fault & SGM41542_WD_FAULT) != 0) {
      // A later poll may qualify the same adapter again after VBUS drops.
      StopUsbPower (VITA_USB_PORT_WATCHDOG);
      return;
    }
  }

  mUsbRequireUnplug = TRUE;
  StopUsbPower (VITA_USB_PORT_VBUS_LOST);
}

STATIC
VOID
MaintainUsbPower (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT64      Now;
  UINT64      Elapsed;
  BOOLEAN     Present;
  BOOLEAN     Sourcing;
  UINT8       Role;
  UINT8       Alert;

  if (mUsbBootRole == 0) {
    // No host role to manage, but a charger may still be attached.
    if (!EFI_ERROR (ReadUsbVbus (&Present, &Sourcing))) {
      MaintainCharger (Present, Sourcing);
    }

    return;
  }

  Now = GetPerformanceCounter ();
  Elapsed = GetTimeInNanoSecond (Now - mUsbWatchdogCounter);
  Status = ReadUsbVbus (&Present, &Sourcing);
  if (!EFI_ERROR (Status)) {
    Status = ReadUsbCc (&Role);
  }

  // A concurrent RTC transaction may briefly own I2C6. A busy sample
  // must never extend VBUS or qualify a new attachment.
  if ((Status == EFI_NOT_READY) &&
      (GetTimeInNanoSecond (Now - mUsbLastSampleCounter) < USB_I2C_BUSY_LIMIT_NS) &&
      (Elapsed < USB_WATCHDOG_LIMIT_NS))
  {
    return;
  }

  if (EFI_ERROR (Status)) {
    if (mUsbStatus.State != VITA_USB_PORT_SINK) {
      StopUsbPower (VITA_USB_PORT_IO_ERROR);
    }
    return;
  }

  mUsbLastSampleCounter = Now;
  switch (mUsbStatus.State) {
    case VITA_USB_PORT_SOURCE:
    case VITA_USB_PORT_VERIFY:
      if (Role != mUsbBootRole) {
        StopUsbPower (VITA_USB_PORT_CC_CHANGED);
      } else if (!Sourcing) {
        HandleUsbVbusLoss ();
      } else if (Elapsed >= USB_WATCHDOG_LIMIT_NS) {
        StopUsbPower (VITA_USB_PORT_WATCHDOG);
      } else if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ALERT, &Alert, 1))) {
        StopUsbPower (VITA_USB_PORT_IO_ERROR);
      } else if ((Alert & HUSB311_CC_CHANGED) != 0) {
        // Requalify even if CC returned to the same state between polls.
        StopUsbPower (VITA_USB_PORT_CC_CHANGED);
      } else if ((Elapsed >= USB_WATCHDOG_REFRESH_NS) && !RefreshUsbWatchdog (Now)) {
        StopUsbPower (VITA_USB_PORT_IO_ERROR);
      } else {
        mUsbStatus.State  = VITA_USB_PORT_SOURCE;
        mUsbStatus.Reason = VITA_USB_PORT_OK;
      }

      break;

    case VITA_USB_PORT_SINK:
      MaintainCharger (Present, Sourcing);
      // Keep the port in sink mode as long as an external supply is present.
      if (Present) {
        if (Sourcing || (mUsbStatus.Reason == VITA_USB_PORT_IO_ERROR)) {
          StopUsbPower (Sourcing ? mUsbStatus.Reason : VITA_USB_PORT_EXTERNAL_VBUS);
        } else {
          mUsbStatus.Reason = VITA_USB_PORT_EXTERNAL_VBUS;
        }
      } else if ((GetTimeInNanoSecond (Now - mUsbAttachCounter) >= USB_ROLE_WINDOW_NS) &&
                 StopUsbPower (mUsbStatus.Reason) &&
                 WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RP, 1))
      {
        mUsbStatus.State = VITA_USB_PORT_WAIT_RD;
      }

      break;

    case VITA_USB_PORT_WAIT_RD:
      if (Present) {
        StopUsbPower (VITA_USB_PORT_EXTERNAL_VBUS);
      } else if ((Role == mUsbBootRole) && !mUsbRequireUnplug) {
        if (WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, Role, 1) &&
            WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ALERT, HUSB311_CC_CHANGED, 2))
        {
          mUsbAttachCounter = Now;
          mUsbStatus.State = VITA_USB_PORT_QUALIFY;
        } else {
          StopUsbPower (VITA_USB_PORT_IO_ERROR);
        }
      } else if (GetTimeInNanoSecond (Now - mUsbAttachCounter) >= USB_ROLE_WINDOW_NS) {
        if (Role != mUsbBootRole) {
          mUsbRequireUnplug = FALSE;
        }

        // Give a partner acting as a source its own opportunity to attach.
        StopUsbPower (Role != 0 && Role != mUsbBootRole ? VITA_USB_PORT_WRONG_CC : mUsbStatus.Reason);
      }

      break;

    case VITA_USB_PORT_QUALIFY:
      if (Present || (Role != mUsbBootRole)) {
        StopUsbPower (Present ? VITA_USB_PORT_EXTERNAL_VBUS : VITA_USB_PORT_CC_CHANGED);
      } else if (GetTimeInNanoSecond (Now - mUsbAttachCounter) >= USB_ATTACH_DEBOUNCE_NS) {
        if (!UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_VOLTAGE, SGM41542_BOOST_MASK, SGM41542_BOOST_5V) ||
            !UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_TIMER, SGM41542_WATCHDOG, SGM41542_WATCHDOG) ||
            EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ALERT, &Alert, 1)))
        {
          StopUsbPower (VITA_USB_PORT_IO_ERROR);
        } else if ((Alert & HUSB311_CC_CHANGED) != 0) {
          StopUsbPower (VITA_USB_PORT_CC_CHANGED);
        } else if (EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) || Present ||
                   !UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, 0, SGM41542_OTG_ENABLE | SGM41542_KICK))
        {
          StopUsbPower (Present ? VITA_USB_PORT_EXTERNAL_VBUS : VITA_USB_PORT_IO_ERROR);
        } else {
          mUsbWatchdogCounter = Now;
          mUsbStatus.State    = VITA_USB_PORT_VERIFY;
        }
      }

      break;
  }
}

STATIC
BOOLEAN
IsUsbPortVariable (
  IN CONST CHAR16    *Name,
  IN CONST EFI_GUID  *Guid
  )
{
  return (Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mUsbPortGuid) &&
         ((StrCmp (Name, VITA_USB_PORT_VARIABLE_NAME) == 0) ||
          (StrCmp (Name, VITA_USB_PORT_STOP_NAME) == 0));
}

STATIC
EFI_STATUS
GetUsbPortStatus (
  IN  BOOLEAN  Stop,
  OUT UINT32   *Attributes OPTIONAL,
  IN OUT UINTN *Size,
  OUT VOID     *Data OPTIONAL
  )
{
  if (!mWindows || !EfiAtRuntime () || (mI2c == NULL)) {
    return EFI_NOT_FOUND;
  }

  if (Size == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (*Size < sizeof (mUsbStatus)) {
    *Size = sizeof (mUsbStatus);
    return EFI_BUFFER_TOO_SMALL;
  }

  if (Data == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (InterlockedCompareExchange32 (&mUsbPollBusy, 0, 1) != 0) {
    return EFI_NOT_READY;
  }

  // Both names are synthetic. The stop request also uses GetVariable so
  // Windows never has to issue a nonvolatile firmware-variable write.
  if (Stop) {
    if (mUsbBootRole != 0) {
      // A power transition is not evidence that a faulted adapter was removed.
      StopUsbPower (VITA_USB_PORT_STOPPED);
    }
  } else {
    MaintainUsbPower ();
  }

  CopyMem (Data, &mUsbStatus, sizeof (mUsbStatus));
  InterlockedCompareExchange32 (&mUsbPollBusy, 1, 0);
  *Size = sizeof (mUsbStatus);
  if (Attributes != NULL) {
    *Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
  }

  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
FindBatteryBus (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    Handle;
  UINTN                         Size;
  ROCKCHIP_I2C_MASTER_PROTOCOL  *Bus;

  do {
    Size = sizeof (Handle);
    Status = gBS->LocateHandle (ByRegisterNotify, NULL, mI2cRegistration, &Size, &Handle);
    if (EFI_ERROR (Status)) {
      return;
    }

    Status = gBS->HandleProtocol (Handle, &gRockchipI2cMasterProtocolGuid, (VOID **)&Bus);
    if (EFI_ERROR (Status) || (Bus->Bus != VITA_POWER_I2C_BUS)) {
      continue;
    }

    Status = gBS->HandleProtocol (Handle, &gEfiI2cMasterProtocolGuid, (VOID **)&mI2c);
    if (!EFI_ERROR (Status)) {
      gBS->CloseEvent (Event);
      return;
    }
  } while (TRUE);
}

STATIC
EFI_STATUS
VerifyGauge (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT8       Id;
  UINT8       State;
  UINT8       Life[3];

  Status = ReadRegister (CW2217_ADDRESS, CW2217_CHIP_ID, &Id, 1);
  if (EFI_ERROR (Status) || (Id != 0xA0)) {
    return EFI_DEVICE_ERROR;
  }

  Status = ReadRegister (CW2217_ADDRESS, CW2217_STATE, &State, 1);
  if (EFI_ERROR (Status) || ((State & CW2217_READY) != CW2217_READY)) {
    return EFI_DEVICE_ERROR;
  }

  // CYCLECNT counts sixteenths of a cycle. SOH is a percentage.
  mGaugeCycles = 0;
  mGaugeHealth = VITA_BATTERY_HEALTH_UNKNOWN;
  if (!EFI_ERROR (ReadRegister (CW2217_ADDRESS, CW2217_CYCLES, Life, sizeof (Life)))) {
    mGaugeCycles = (((UINT32)Life[0] << 8) | Life[1]) / 16;
    if ((Life[2] >= 1) && (Life[2] <= 100)) {
      mGaugeHealth = Life[2];
    }
  }

  return EFI_SUCCESS;
}

// Fill Gauge with registers VCELL through CURRENT. One block read does it.
// A gauge that will not read across its reserved registers gets the four
// fields read one by one from then on.
STATIC
EFI_STATUS
ReadGaugeBlock (
  OUT UINT8  *Gauge
  )
{
  EFI_STATUS  Status;

  if (!mGaugeSplitReads) {
    Status = ReadRegister (CW2217_ADDRESS, CW2217_VCELL, Gauge, CW2217_BLOCK_BYTES);
    if (!EFI_ERROR (Status) && (Gauge[CW2217_MODE - CW2217_VCELL] == CW2217_MODE_ACTIVE)) {
      return EFI_SUCCESS;
    }

    // The RTC may own the bus for a moment: that says nothing about the gauge.
    if (Status == EFI_NOT_READY) {
      return Status;
    }

    mGaugeSplitReads = TRUE;
  }

  ZeroMem (Gauge, CW2217_BLOCK_BYTES);
  Status = ReadRegister (CW2217_ADDRESS, CW2217_VCELL, Gauge, 4);
  if (!EFI_ERROR (Status)) {
    Status = ReadRegister (CW2217_ADDRESS, CW2217_TEMP, &Gauge[CW2217_TEMP - CW2217_VCELL], 1);
  }

  if (!EFI_ERROR (Status)) {
    Status = ReadRegister (CW2217_ADDRESS, CW2217_MODE, &Gauge[CW2217_MODE - CW2217_VCELL], 1);
  }

  if (!EFI_ERROR (Status)) {
    Status = ReadRegister (CW2217_ADDRESS, CW2217_CURRENT, &Gauge[CW2217_CURRENT - CW2217_VCELL], 2);
  }

  return Status;
}

STATIC
EFI_STATUS
ReadTelemetry (
  OUT VITA_BATTERY_TELEMETRY_V2  *Telemetry
  )
{
  EFI_STATUS  Status;
  UINT8       Gauge[CW2217_BLOCK_BYTES];
  UINT8       Charger;
  UINT32      Millivolts;
  INT32       Current;

  // Windows asks every 2 seconds. Most calls are two transfers: the gauge
  // block and the charger status.
  if (mGaugeVerifyCountdown == 0) {
    Status = VerifyGauge ();
    if (EFI_ERROR (Status)) {
      return Status;
    }

    mGaugeVerifyCountdown = CW2217_VERIFY_EVERY;
  }

  mGaugeVerifyCountdown--;
  Status = ReadGaugeBlock (Gauge);
  if (EFI_ERROR (Status)) {
    mGaugeVerifyCountdown = 0;
    return Status;
  }

  // VCELL is a 14-bit ADC reading. SOC is an 8.8 fixed-point percentage.
  Millivolts = (((Gauge[0] & 0x3F) << 8) | Gauge[1]) * 5 / 16;
  if ((Gauge[CW2217_MODE - CW2217_VCELL] != CW2217_MODE_ACTIVE) ||
      (Millivolts < 2000) || (Millivolts > 4600) || (Gauge[2] > 100))
  {
    mGaugeVerifyCountdown = 0;
    return EFI_DEVICE_ERROR;
  }

  // REG08 has live charger state. Avoid REG09, whose fault bits clear on read.
  Status = ReadRegister (SGM41542_ADDRESS, SGM41542_STATUS, &Charger, 1);
  if (EFI_ERROR (Status)) {
    mGaugeVerifyCountdown = 0;
    return Status;
  }

  // CURRENT is a signed 16-bit reading, positive while charging.
  Current = (INT16)(((UINT16)Gauge[CW2217_CURRENT - CW2217_VCELL] << 8) |
                    Gauge[CW2217_CURRENT - CW2217_VCELL + 1]);

  Telemetry->Version       = VITA_BATTERY_ABI_VERSION_2;
  Telemetry->Charge        = MIN (10000U, Gauge[2] * 100U + Gauge[3] * 100U / 256U);
  Telemetry->Millivolts    = Millivolts;
  Telemetry->Flags         = 0;
  Telemetry->Milliamps     = Current * CW2217_CURRENT_MUL / CW2217_CURRENT_DIV;
  Telemetry->DeciCelsius   = (INT32)Gauge[CW2217_TEMP - CW2217_VCELL] * 5 - 400;
  Telemetry->CycleCount    = mGaugeCycles;
  Telemetry->HealthPercent = mGaugeHealth;
  if (((Charger & SGM41542_POWER_GOOD) != 0) &&
      ((Charger & SGM41542_BUS_STATE) != SGM41542_BUS_OTG))
  {
    Telemetry->Flags = VITA_BATTERY_ONLINE;
    switch (Charger & SGM41542_CHARGE_MASK) {
      case SGM41542_PRECHARGE:
      case SGM41542_FAST_CHARGE:
        Telemetry->Flags |= VITA_BATTERY_CHARGING;
        break;
      case SGM41542_CHARGE_DONE:
        Telemetry->Flags |= VITA_BATTERY_FULL;
        break;
    }
  }

  return EFI_SUCCESS;
}

STATIC
BOOLEAN
IsTelemetryVariable (
  IN CONST CHAR16    *Name,
  IN CONST EFI_GUID  *Guid
  )
{
  return (Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mTelemetryGuid) &&
         (StrCmp (Name, VITA_BATTERY_VARIABLE_NAME) == 0);
}

STATIC
EFI_STATUS
EFIAPI
GetVariable (
  IN     CHAR16    *Name,
  IN     EFI_GUID  *Guid,
  OUT    UINT32    *Attributes OPTIONAL,
  IN OUT UINTN     *Size,
  OUT    VOID      *Data OPTIONAL
  )
{
  EFI_STATUS                 Status;
  VITA_BATTERY_TELEMETRY_V2  Telemetry;
  UINTN                      Wanted;

  if (IsUsbPortVariable (Name, Guid)) {
    return GetUsbPortStatus (StrCmp (Name, VITA_USB_PORT_STOP_NAME) == 0, Attributes, Size, Data);
  }

  if (!IsTelemetryVariable (Name, Guid)) {
    return mGetVariable (Name, Guid, Attributes, Size, Data);
  }

  // On Linux, I2C6 can be owned by the kernel via the device tree.
  if (!mWindows || (mI2c == NULL)) {
    return EFI_NOT_FOUND;
  }

  if (Size == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  // A caller with room gets version 2. The first drivers ask with a
  // version 1 buffer and get that layout, marked as version 1.
  if (*Size < sizeof (VITA_BATTERY_TELEMETRY)) {
    *Size = sizeof (VITA_BATTERY_TELEMETRY);
    return EFI_BUFFER_TOO_SMALL;
  }

  if (Data == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Status = ReadTelemetry (&Telemetry);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Wanted = sizeof (Telemetry);
  if (*Size < sizeof (Telemetry)) {
    Wanted            = sizeof (VITA_BATTERY_TELEMETRY);
    Telemetry.Version = VITA_BATTERY_ABI_VERSION;
  }

  CopyMem (Data, &Telemetry, Wanted);
  *Size = Wanted;
  if (Attributes != NULL) {
    *Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
SetVariable (
  IN CHAR16    *Name,
  IN EFI_GUID  *Guid,
  IN UINT32    Attributes,
  IN UINTN     Size,
  IN VOID      *Data
  )
{
  if (IsTelemetryVariable (Name, Guid) || IsUsbPortVariable (Name, Guid)) {
    return EFI_WRITE_PROTECTED;
  }

  return mSetVariable (Name, Guid, Attributes, Size, Data);
}

STATIC
VOID
EFIAPI
SelectOs (
  IN EXIT_BOOT_SERVICES_OS_CONTEXT  *Context
  )
{
  UINT8    Role;
  UINT8    RoleControl;
  BOOLEAN  Present;
  BOOLEAN  Sourcing;

  mWindows = Context->OsType == ExitBootServicesOsWindows;
  if (!mWindows || (mI2c == NULL)) {
    return;
  }

  // Keep the xHCI PHY mapping chosen by UEFI. Only an already-powered
  // connection can establish which orientation that mapping supports.
  if (!EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &RoleControl, 1)) &&
      !EFI_ERROR (ReadUsbCc (&Role)) && (Role != 0) && (Role == RoleControl) &&
      !EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) && Sourcing &&
      WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ALERT, HUSB311_CC_CHANGED, 2))
  {
    mUsbBootRole     = Role;
    mUsbStatus.BootCc = (Role == HUSB311_ROLE_CC1) ? 1 : 2;
    if (RefreshUsbWatchdog (GetPerformanceCounter ())) {
      mUsbStatus.State = VITA_USB_PORT_SOURCE;
      mUsbLastSampleCounter = mUsbWatchdogCounter;
    } else {
      StopUsbPower (VITA_USB_PORT_IO_ERROR);
    }
  }
}

STATIC
VOID
EFIAPI
ConvertPointers (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mI2c);
  EfiConvertPointer (0, (VOID **)&mGetVariable);
  EfiConvertPointer (0, (VOID **)&mSetVariable);
}

EFI_STATUS
EFIAPI
BatteryRuntimeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                             Status;
  EFI_EVENT                              VirtualEvent;
  EFI_EVENT                              I2cEvent;
  EXIT_BOOT_SERVICES_OS_NOTIFY_PROTOCOL   *OsNotify;

  Status = gBS->LocateProtocol (&gExitBootServicesOsNotifyProtocolGuid, NULL, (VOID **)&OsNotify);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL, TPL_NOTIFY, ConvertPointers, NULL,
                  &gEfiEventVirtualAddressChangeGuid, &VirtualEvent
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = OsNotify->RegisterHandler (OsNotify, SelectOs);
  if (EFI_ERROR (Status)) {
    gBS->CloseEvent (VirtualEvent);
    return Status;
  }

  I2cEvent = EfiCreateProtocolNotifyEvent (
               &gRockchipI2cMasterProtocolGuid, TPL_CALLBACK, FindBatteryBus,
               NULL, &mI2cRegistration
               );
  if (I2cEvent == NULL) {
    OsNotify->UnregisterHandler (OsNotify, SelectOs);
    gBS->CloseEvent (VirtualEvent);
    return EFI_OUT_OF_RESOURCES;
  }

  if (FixedPcdGetBool (PcdUsbCLateAttachTest)) {
    Status = gBS->InstallProtocolInterface (&ImageHandle, &gRockchipUsbCParkProtocolGuid,
                                            EFI_NATIVE_INTERFACE, &mUsbPark);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "Vita Pro USB-C: cannot install parked handoff protocol: %r\n", Status));
    }
  }

  // The synthetic variable is evaluated on demand. It never occupies NVRAM.
  mGetVariable = gRT->GetVariable;
  mSetVariable = gRT->SetVariable;
  gRT->GetVariable = GetVariable;
  gRT->SetVariable = SetVariable;
  gRT->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gRT, gRT->Hdr.HeaderSize, &gRT->Hdr.CRC32);
  return EFI_SUCCESS;
}
