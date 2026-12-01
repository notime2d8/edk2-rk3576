// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <PiDxe.h>
#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/GpioLib.h>
#include <Library/IoLib.h>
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
#include "../../Include/VitaUsbDp.h"
#include "../../Include/VitaCharger.h"
#include "UsbPd.h"
#include "UsbPdDpSrc.h"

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
// The HUSB311's ALERT line: GPIO0_D1, active low (the board's device tree).
// Reading it costs no I2C transfer, which is what lets the OS poll every
// few milliseconds while a Power Delivery source is attached.
#define GPIO0_BASE                 0x27320000U
#define GPIO0_SIZE                 0x1000U
#define GPIO_EXT_PORT              0x70
#define PD_ALERT_PIN               BIT25
// While polled fast, the full check of VBUS and CC still runs this often.
#define PD_FULL_CHECK_MS           250
// No offer this long after attaching: an ordinary charger.
#define PD_OFFER_WAIT_MS           6000
// After a contract ends (a hard reset drops VBUS for about a second), keep
// presenting Rd this long before looking for a device to power.
#define PD_HOLD_SINK_MS            2500
// A Power Delivery source sends its capabilities within a few hundred
// milliseconds of the receiver coming on, unless it stopped offering long
// ago (they went unanswered while the firmware booted). Hard Reset starts
// it again, at the price of VBUS going away for about a second: only with
// enough charge in the battery to ride that out.
#define PD_SILENT_SOURCE_MS        700
#define PD_RESTART_WAIT_MS         2500
#define PD_RESTART_MIN_CHARGE      10      // percent
#define DP_SINK_STEP_MS            1500
// The fast-poll name was read this recently: the driver that keeps Power
// Delivery going is alive (it reads that name at least every 2 s).
#define PD_POLLER_ALIVE_MS         5000
// After the boost converter is turned off for a power-off or sleep: how
// long to wait for the HUSB311 to stop seeing VBUS, and then for the rest
// of the way down (its comparator lets go at about 4 V).
#define USB_VBUS_DRAIN_MS          500
#define USB_VBUS_DRAIN_STEP_MS     10
#define USB_VBUS_DRAIN_TAIL_MS     150
#define DP_SINK_TOTAL_MS           6000

typedef struct {
  UINTN                OperationCount;
  EFI_I2C_OPERATION    Operation[2];
} BATTERY_I2C_REQUEST;

STATIC EFI_GUID                 mTelemetryGuid = VITA_BATTERY_VARIABLE_GUID;
STATIC EFI_I2C_MASTER_PROTOCOL  *mI2c;
STATIC VOID                     *mI2cRegistration;
STATIC EFI_GET_VARIABLE         mGetVariable;
STATIC EFI_SET_VARIABLE         mSetVariable;
STATIC EFI_RESET_SYSTEM         mResetSystem;
STATIC BOOLEAN                  mWindows;
STATIC EFI_GUID                 mUsbPortGuid = VITA_USB_PORT_VARIABLE_GUID;
STATIC VITA_USB_PORT_STATUS      mUsbStatus  = { VITA_USB_PORT_VERSION, VITA_USB_PORT_UNAVAILABLE, 0, 0, 0 };
STATIC UINT8                    mUsbBootRole;    // the CC pin the SuperSpeed lanes are set up for
STATIC UINT8                    mUsbActiveRole;  // the CC pin the attached device is on
STATIC UINT64                   mUsbAttachCounter;
STATIC BOOLEAN                  mUsbRequireUnplug;
STATIC BOOLEAN                  mUsbLookReversed;
STATIC UINT64                   mUsbLastSampleCounter;
STATIC UINT64                   mUsbWatchdogCounter;
STATIC volatile UINT32          mUsbPollBusy;
STATIC BOOLEAN                  mChargeLimitsSet;
STATIC BOOLEAN                  mChargeInputSet;
STATIC UINTN                    mGpio0;          // 0: the ALERT line cannot be read, no Power Delivery
STATIC PD_PORT                  mPd;
STATIC BOOLEAN                  mPdPolled;       // the OS reads the fast-poll name
STATIC BOOLEAN                  mPdGaveUp;       // this charger made no offer
STATIC BOOLEAN                  mPdRestarted;    // Hard Reset was sent to this charger once
STATIC UINT64                   mPdAttachMs;
STATIC UINT64                   mPdHoldSinkUntilMs;
STATIC UINT64                   mPdLastFullMs;
STATIC UINT64                   mPdLastPollMs;   // the fast-poll name was last read
STATIC UINT32                   mPdAttachCaps;   // mPd.CapsSeen when this charger was attached
STATIC PD_DP_PORT               mDp;             // DisplayPort Alt Mode as the 5 V source
STATIC EFI_GUID                 mUsbDpGuid = VITA_USB_DP_PROTOCOL_GUID;
STATIC EFI_GUID                 mChargerGuid = VITA_CHARGER_PROTOCOL_GUID;

STATIC_ASSERT (sizeof (VITA_USB_PORT_STATUS) == 20, "USB port status layout");
STATIC_ASSERT (sizeof (VITA_USB_PD_STATUS) == 56, "USB PD status layout");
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
         UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_VOLTAGE, SGM41542_OVP_MASK, SGM41542_OVP_14V) &&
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
//
// Charging on, and the input limit the contract allows (December 1, 2026).
// Under Windows the charger was found with charging disabled (register 0x01
// bit 4 clear) and the input limit at the 500 mA of a voltage transition
// although a 9 V, 2 A contract was in force; Android on the same handheld
// had 0x1A and 2 A and charged at 16 W.  What clears them is not found, so
// they are put back here, at most every two seconds while a charger
// supplies the port, and counted (VitaProChargerRegs shows the counts).
//
#define SGM41542_CHARGE_ENABLE  BIT4   // register 0x01, CHG_CONFIG
#define SGM41542_HIZ            BIT7   // register 0x00, EN_HIZ

STATIC UINT64  mChargeKeepCounter;
STATIC UINT32  mChargeEnableFixes;
STATIC UINT32  mChargeInputFixes;

// Charge limit (December 1, 2026, the user: "a charge limiter ... for like
// 80, 85, 90, 95%").  VitaProChargeLimit, one byte under the USB port GUID:
// 0 or 100 and above is no limit, 50 to 99 a percentage.  At the limit
// charging is switched off (CHG_CONFIG clear: the charger keeps supplying
// the system from the adapter and the battery rests); it comes back
// CHARGE_LIMIT_RESUME points below.  Windows sets it with
// SetFirmwareEnvironmentVariable (VitaControl); the value is kept here and
// also handed to the variable store, so that where the store takes the
// write the limit holds from power-on, off-mode charging included.  The
// percentage is the last gauge reading (ReadTelemetry), at most
// CHARGE_LIMIT_STALE_NS old; with none the limit is not applied.
//
#define VITA_CHARGE_LIMIT_NAME   L"VitaProChargeLimit"
#define CHARGE_LIMIT_MIN         50U
#define CHARGE_LIMIT_RESUME      3U
#define CHARGE_LIMIT_STALE_NS    60000000000ULL

STATIC UINT8    mChargeLimit;        // 0: none
STATIC BOOLEAN  mChargeLimitLoaded;  // the stored value was looked for
STATIC BOOLEAN  mChargeHold;         // charging is off because of the limit
STATIC UINT32   mChargeLimitStops;   // times charging was switched off for it
STATIC UINT32   mLastCharge;         // hundredths of a percent
STATIC UINT64   mLastChargeCounter;  // 0: no reading yet

STATIC
UINT8
ChargeLimitValue (
  IN UINT8  Value
  )
{
  return ((Value >= CHARGE_LIMIT_MIN) && (Value < 100)) ? Value : 0;
}

// Whether the limit says the battery must not be charged now.
STATIC
BOOLEAN
ChargeLimitHolds (
  VOID
  )
{
  UINT8  Stored;
  UINTN  Size;

  if (!mChargeLimitLoaded && !EfiAtRuntime ()) {
    mChargeLimitLoaded = TRUE;
    Size               = sizeof (Stored);
    if ((mGetVariable != NULL) &&
        !EFI_ERROR (mGetVariable (VITA_CHARGE_LIMIT_NAME, &mUsbPortGuid, NULL, &Size, &Stored)) &&
        (Size == sizeof (Stored)))
    {
      mChargeLimit = ChargeLimitValue (Stored);
    }
  }

  if ((mChargeLimit == 0) || (mLastChargeCounter == 0) ||
      (GetTimeInNanoSecond (GetPerformanceCounter () - mLastChargeCounter) > CHARGE_LIMIT_STALE_NS))
  {
    mChargeHold = FALSE;
  } else if (mLastCharge >= (UINT32)mChargeLimit * 100U) {
    mChargeHold = TRUE;
  } else if (mLastCharge + CHARGE_LIMIT_RESUME * 100U <= (UINT32)mChargeLimit * 100U) {
    mChargeHold = FALSE;
  }

  return mChargeHold;
}

STATIC
VOID
KeepCharging (
  VOID
  )
{
  UINT64  Now;
  UINT8   Value;
  UINT8   Want;
  UINT32  Milliamps;

  Now = GetPerformanceCounter ();
  if ((mChargeKeepCounter != 0) && (GetTimeInNanoSecond (Now - mChargeKeepCounter) < 2000000000ULL)) {
    return;
  }

  mChargeKeepCounter = Now;
  if (ChargeLimitHolds ()) {
    if (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &Value, 1)) &&
        ((Value & SGM41542_OTG_ENABLE) == 0) && ((Value & SGM41542_CHARGE_ENABLE) != 0))
    {
      if (WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, Value & (UINT8) ~SGM41542_CHARGE_ENABLE, 1)) {
        mChargeLimitStops++;
      }
    }
  } else if (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &Value, 1)) &&
             ((Value & SGM41542_OTG_ENABLE) == 0) && ((Value & SGM41542_CHARGE_ENABLE) == 0))
  {
    // Also the path by which a limit lets go: that resume counts here too.
    if (WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, Value | SGM41542_CHARGE_ENABLE, 1)) {
      mChargeEnableFixes++;
    }
  }

  if (EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT, &Value, 1))) {
    return;
  }

  Want = Value & (UINT8) ~SGM41542_HIZ;
  if ((mPd.State == PdReady) && (mPd.ContractMv != 0) && (mPd.Pending == 0)) {
    Milliamps = MIN (MAX (mPd.ContractMa, 500U), 3000U);
    Want      = (Want & (UINT8) ~SGM41542_IINDPM_MASK) | (UINT8)((Milliamps - 100) / 100);
  }

  if (Want != Value) {
    if (WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_INPUT, Want, 1)) {
      mChargeInputFixes++;
    }
  }
}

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

  if (mChargeLimitsSet) {
    KeepCharging ();
  }

  if (!mChargeLimitsSet) {
    mChargeLimitsSet = SetChargeLimits ();
  }

  // Type-C current only applies without a Power Delivery contract, and
  // not while one is being made.
  if (mChargeLimitsSet && !mChargeInputSet && (mPd.State <= PdWaitCaps) && (mPd.ContractMv == 0)) {
    mChargeInputSet = SetChargeInput ();
  }
}

STATIC
UINT64
NowMs (
  VOID
  )
{
  return DivU64x32 (GetTimeInNanoSecond (GetPerformanceCounter ()), 1000000U);
}

STATIC
BOOLEAN
PdRead (
  IN  VOID   *Context,
  IN  UINT8  Register,
  OUT UINT8  *Data,
  IN  UINTN  Length
  )
{
  return !EFI_ERROR (ReadRegister (HUSB311_ADDRESS, Register, Data, Length));
}

STATIC
BOOLEAN
PdWrite (
  IN VOID         *Context,
  IN UINT8        Register,
  IN CONST UINT8  *Data,
  IN UINTN        Length
  )
{
  UINT8                   Frame[1 + 3 + PD_MAX_OBJECTS * 4];
  EFI_I2C_REQUEST_PACKET  Request = { 1, { { 0, (UINT32)Length + 1, Frame } } };

  if (Length > sizeof (Frame) - 1) {
    return FALSE;
  }

  Frame[0] = Register;
  CopyMem (&Frame[1], Data, Length);
  return !EFI_ERROR (mI2c->StartRequest (mI2c, HUSB311_ADDRESS, &Request, NULL, NULL)) &&
         (Request.Operation[0].LengthInBytes == Length + 1);
}

STATIC
VOID
SetInputLimit (
  IN UINT8  Code
  )
{
  UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_INPUT, SGM41542_IINDPM_MASK, Code);
}

// The source is about to change its voltage: draw at most 500 mA until
// the new contract is confirmed.
STATIC
VOID
PdTransition (
  IN VOID    *Context,
  IN UINT32  Millivolts
  )
{
  SetInputLimit (SGM41542_IINDPM_500MA);
}

STATIC
VOID
PdContract (
  IN VOID    *Context,
  IN UINT32  Millivolts,
  IN UINT32  Milliamps
  )
{
  if (Millivolts == 0) {
    // Back on 5 V with Type-C current: start low and let SetChargeInput
    // raise it to what CC advertises.
    SetInputLimit (SGM41542_IINDPM_500MA);
    mChargeInputSet = FALSE;
    return;
  }

  Milliamps = MIN (MAX (Milliamps, 500U), 3000U);
  SetInputLimit ((UINT8)((Milliamps - 100) / 100));
}

STATIC CONST PD_HW  mPdHw = { PdRead, PdWrite, PdTransition, PdContract, NULL };

STATIC
UINT64
DpNowUs (
  IN VOID  *Context
  )
{
  return DivU64x32 (GetTimeInNanoSecond (GetPerformanceCounter ()), 1000U);
}

STATIC
VOID
DpDelayUs (
  IN VOID    *Context,
  IN UINT32  Microseconds
  )
{
  MicroSecondDelay (Microseconds);
}

// The charger's 5 V boost converter off or on, for a partner that stopped
// listening for Power Delivery before the firmware got to it.
STATIC
VOID
DpVbusSet (
  IN VOID     *Context,
  IN BOOLEAN  On
  )
{
  if (On) {
    UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, 0, SGM41542_OTG_ENABLE | SGM41542_KICK);
  } else {
    UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, SGM41542_OTG_ENABLE | SGM41542_KICK, 0);
  }
}

STATIC CONST PD_DP_HW  mDpHw = { PdRead, PdWrite, DpNowUs, DpDelayUs, DpVbusSet, NULL };

STATIC
VOID
PdStop (
  IN BOOLEAN  HoldSink
  );

STATIC
EFI_STATUS
ReadUsbVbus (
  OUT BOOLEAN  *Present,
  OUT BOOLEAN  *Sourcing
  );

// The battery can carry the system while a source restarts and VBUS is
// gone. A gauge that does not answer counts as no.
STATIC
BOOLEAN
BatteryCanRideOut (
  VOID
  )
{
  UINT8  Gauge[4];

  // VCELL then SOC, whose first byte is whole percent.
  return !EFI_ERROR (ReadRegister (CW2217_ADDRESS, CW2217_VCELL, Gauge, sizeof (Gauge))) &&
         (Gauge[2] <= 100) && (Gauge[2] >= PD_RESTART_MIN_CHARGE);
}

// DisplayPort Alt Mode with the partner supplying VBUS (a dock or monitor
// that charges the handheld): the sink engine makes the contract and takes
// the USB host data role, then the mode's messages go out in between its
// own. Flipped says which CC pin the plug is on. FALSE: not tried, or no
// contract or no host role.
STATIC
BOOLEAN
EnterUsbDpAsSink (
  OUT BOOLEAN  *Flipped
  )
{
  CONST UINT32  *SinkCap;
  UINT32        SinkCaps;
  UINT64        Now;
  UINT64        End;
  UINT64        Deadline;
  UINT32        Seen;
  BOOLEAN       Restarted;
  BOOLEAN       Asked;
  UINT8         Cc;
  UINT8         Cc1;
  UINT8         Cc2;
  UINT8         Tx;
  UINT8         Rx;

  if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Cc, 1)) ||
      ((Cc & HUSB311_CC_LOOKING) != 0) || ((Cc & HUSB311_CC_AS_SINK) == 0))
  {
    return FALSE;
  }

  Cc1 = Cc & 3;
  Cc2 = (Cc >> 2) & 3;
  if ((Cc1 == 0) == (Cc2 == 0)) {
    return FALSE;
  }

  *Flipped = Cc2 != 0;

  // The charge limits first: they raise the charger's over-voltage
  // threshold, which a 9 V contract needs.
  if (!mChargeLimitsSet) {
    mChargeLimitsSet = SetChargeLimits ();
    if (!mChargeLimitsSet) {
      return FALSE;
    }
  }

  Now = NowMs ();
  if (mPd.State == PdOff) {
    mPdAttachCaps = mPd.CapsSeen;
    if (!PdAttach (&mPd, &mPdHw, *Flipped, Now)) {
      return FALSE;
    }

    mPdAttachMs = Now;
  }

  // The contract. Each step has its own time limit, and the whole a hard one.
  Restarted = FALSE;
  Seen      = mPd.CapsSeen;
  End       = Now + PD_SILENT_SOURCE_MS;
  Deadline  = Now + DP_SINK_TOTAL_MS;
  while (mPd.State != PdReady) {
    Now = NowMs ();
    if (Now > Deadline) {
      return FALSE;
    }

    PdService (&mPd, &mPdHw, Now);
    if (mPd.CapsSeen != Seen) {
      Seen = mPd.CapsSeen;
      End  = Now + DP_SINK_STEP_MS;
    } else if (Now > End) {
      if (Restarted || (Seen != mPdAttachCaps) || !BatteryCanRideOut () || !PdHardReset (&mPd, &mPdHw, Now)) {
        return FALSE;
      }

      Restarted    = TRUE;
      mPdRestarted = TRUE;
      End          = Now + PD_RESTART_WAIT_MS;
    }

    MicroSecondDelay (500);
  }

  // The USB host data role: only that end may ask a partner for its modes.
  Asked = FALSE;
  End   = NowMs () + DP_SINK_STEP_MS;
  while (!mPd.DataHost || (mPd.Pending != 0)) {
    Now = NowMs ();
    if ((mPd.State != PdReady) || (Now > End)) {
      return FALSE;
    }

    if (!Asked && !mPd.DataHost) {
      Asked = PdAskDataHost (&mPd, &mPdHw);
    }

    MicroSecondDelay (500);
    PdService (&mPd, &mPdHw, NowMs ());
  }

  Tx      = mPd.TxId;
  Rx      = mPd.LastRxId;
  SinkCap = PdSinkCaps (&SinkCaps);
  PdDpEnterAsSink (&mDp, &mDpHw, &Tx, &Rx, SinkCap, SinkCaps);
  mPd.TxId     = Tx;
  mPd.LastRxId = Rx;
  if (!mDp.Contract || (mDp.HardResets != 0)) {
    // The partner started the contract over while the mode was being
    // entered: nothing is configured, and the sink engine begins again
    // when the OS polls.
    mDp.Configured = FALSE;
    mDp.Hpd        = FALSE;
    PdStop (TRUE);
  }

  return TRUE;
}

// From the board library, in UsbHcd's ExitBootServices handler, when the
// "USB-C DisplayPort" setup option is on and a sink is attached with 5 V
// on. What it leaves running is answered by MaintainUsbPower while the OS
// polls the port.
STATIC
EFI_STATUS
EFIAPI
EnterUsbDp (
  IN  BOOLEAN             Vconn,
  OUT VITA_USB_DP_RESULT  *Result
  )
{
  BOOLEAN  Present;
  BOOLEAN  Sourcing;
  BOOLEAN  Flipped;

  Result->Configured  = FALSE;
  Result->Hpd         = FALSE;
  Result->PinName     = '-';
  Result->Step        = (UINT8)PdDpStepNone;
  Result->Orientation = 0;
  if ((mI2c == NULL) || EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) || !Present) {
    return EFI_NOT_READY;
  }

  if (Sourcing) {
    // The sink side is not in use while this end supplies VBUS.
    PdStop (FALSE);
    PdDpEnter (&mDp, &mDpHw, Vconn, VITA_USB_DP_SOURCE_MA);
  } else {
    mDp.Step = PdDpStepNone;
    if (!EnterUsbDpAsSink (&Flipped)) {
      DEBUG ((
        DEBUG_INFO,
        "Vita Pro USB-C DP alt mode as the sink: no contract or no host role; PD state %u, offers %u, "
        "host %u, hard resets sent %u\n",
        (UINT32)mPd.State,
        mPd.CapsSeen,
        mPd.DataHost,
        mPd.HardResetsSent
        ));
      return EFI_NOT_READY;
    }

    Result->Orientation = Flipped ? 2 : 1;
  }

  Result->Configured = mDp.Configured;
  Result->Hpd        = mDp.Hpd;
  Result->PinName    = mDp.PinName;
  Result->Step       = (UINT8)mDp.Step;
  DEBUG ((
    DEBUG_INFO,
    "Vita Pro USB-C DP alt mode (%a): %a; caps sent %u, VCONN %a, VBUS cycled %u; id 0x%08x mode 0x%08x "
    "status 0x%08x config 0x%08x; pin %c, HPD %a; tx failures %u, bus errors %u\n",
    mDp.SinkRole ? "sink" : "source",
    PdDpStepName (mDp.Step),
    mDp.CapsSent,
    mDp.Vconn ? "on" : "off",
    mDp.VbusCycled,
    mDp.IdHeader,
    mDp.ModeVdo,
    mDp.StatusVdo,
    mDp.ConfigVdo,
    mDp.PinName,
    mDp.Hpd ? "high" : "low",
    mDp.TxFailures,
    mDp.BusErrors
    ));
  return EFI_SUCCESS;
}

STATIC VITA_USB_DP_PROTOCOL  mUsbDp = { EnterUsbDp };

STATIC
BOOLEAN
PdAlertAsserted (
  VOID
  )
{
  return (mGpio0 != 0) && ((MmioRead32 (mGpio0 + GPIO_EXT_PORT) & PD_ALERT_PIN) == 0);
}

STATIC
VOID
PdStop (
  IN BOOLEAN  HoldSink
  )
{
  if (mPd.State == PdOff) {
    return;
  }

  // Dropped with a contract in force and the source still attached (the OS
  // stopped polling, or is going to sleep): the source keeps its voltage
  // and sends nothing more, so the next attachment may restart it once.
  if (!HoldSink && (mPd.ContractMv != 0)) {
    mPdRestarted = FALSE;
  }

  PdDetach (&mPd, &mPdHw);
  if (mDp.SinkRole) {
    // A DisplayPort partner entered from the sink side goes with the contract.
    mDp.Configured = FALSE;
    mDp.Hpd        = FALSE;
    mDp.Step       = PdDpStepNone;
  }

  if (HoldSink) {
    mPdHoldSinkUntilMs = NowMs () + PD_HOLD_SINK_MS;
  }

  // Put back the orientation the host role was parked on at boot.
  if (mUsbBootRole != 0) {
    UpdateUsbPowerRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, HUSB311_PLUG_REVERSE,
                            (mUsbBootRole == HUSB311_ROLE_CC2) ? HUSB311_PLUG_REVERSE : 0);
  }
}

// The charger and, when the OS polls fast enough, Power Delivery. Called
// while the port presents Rd.
STATIC
VOID
MaintainSink (
  IN BOOLEAN  Present,
  IN BOOLEAN  Sourcing
  )
{
  UINT64  Now;
  UINT8   Cc;
  UINT8   Cc1;
  UINT8   Cc2;

  MaintainCharger (Present, Sourcing);
  if (!Present || Sourcing) {
    PdStop (!Sourcing);
    mPdGaveUp = FALSE;
    // Still inside the hold: VBUS is away because the source is starting
    // over. After it, the charger was unplugged.
    if (NowMs () >= mPdHoldSinkUntilMs) {
      mPdRestarted = FALSE;
    }

    return;
  }

  Now = NowMs ();
  if (mPd.State != PdOff) {
    PdService (&mPd, &mPdHw, Now);
    if ((mPd.State == PdWaitCaps) && (mPd.CapsSeen == mPdAttachCaps)) {
      if (!mPdRestarted && (Now - mPdAttachMs > PD_SILENT_SOURCE_MS) && BatteryCanRideOut ()) {
        // A source that stopped offering before anything here listened
        // (it was plugged in during boot): ask it to start over, once.
        mPdRestarted       = TRUE;
        mPdHoldSinkUntilMs = Now + PD_HOLD_SINK_MS;
        PdHardReset (&mPd, &mPdHw, Now);
      } else if (Now - mPdAttachMs > PD_OFFER_WAIT_MS) {
        PdStop (FALSE);
        mPdGaveUp = TRUE;
      }
    }

    return;
  }

  // The charge limits come first: they raise the charger's over-voltage
  // threshold, which a 9 V contract needs.
  if (!mPdPolled || mPdGaveUp || !mChargeLimitsSet || (mGpio0 == 0)) {
    return;
  }

  if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Cc, 1)) ||
      ((Cc & HUSB311_CC_LOOKING) != 0) || ((Cc & HUSB311_CC_AS_SINK) == 0))
  {
    return;
  }

  Cc1 = Cc & 3;
  Cc2 = (Cc >> 2) & 3;
  if ((Cc1 == 0) == (Cc2 == 0)) {
    // Neither or both pins pulled up: not a single Type-C source.
    return;
  }

  // The counters run on from one attachment to the next: the OS reads them
  // as totals since the start.
  mPdAttachCaps = mPd.CapsSeen;
  if (PdAttach (&mPd, &mPdHw, Cc2 != 0, Now)) {
    mPdAttachMs = Now;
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
    mUsbActiveRole    = mUsbBootRole;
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

//
// Port stop trace: why the port last gave up on a device. One entry per stop
// from the qualify, verify and source states, read from the OS as
// VitaProUsbCPortTrace (same GUID as the port status): a UINT32 count, then
// the newest 32 entries in a ring indexed by count % 32.
//
#pragma pack (1)
typedef struct {
  UINT16    Ms;          // NowMs () low word
  UINT8     State;       // VITA_USB_PORT_* before the stop
  UINT8     Reason;      // VITA_USB_PORT_* the stop gave
  UINT8     CcStatus;    // HUSB311 0x1D
  UINT8     RoleControl; // HUSB311 0x1A
  UINT8     TcpcControl; // HUSB311 0x19
  UINT8     PowerStatus; // HUSB311 0x1E
  UINT8     Alert;       // HUSB311 0x10 low byte
  UINT8     ActiveRole;
  UINT8     BootRole;
  UINT8     Charger;     // SGM41542 power-on configuration register
} USB_STOP_TRACE;

typedef struct {
  UINT32            Count;
  USB_STOP_TRACE    Entry[32];
} USB_STOP_TRACE_LOG;
#pragma pack ()

STATIC USB_STOP_TRACE_LOG  mUsbTrace;

STATIC
VOID
TraceUsbStop (
  IN UINT32  Reason
  )
{
  USB_STOP_TRACE  *Entry;

  if (mUsbStatus.State < VITA_USB_PORT_WAIT_RD) {
    return;
  }

  if (mUsbStatus.State == VITA_USB_PORT_WAIT_RD) {
    // Only a wait that ended with something on a pin: an empty port ends
    // one every two seconds.
    UINT8  Cc;

    if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Cc, 1)) || ((Cc & 0x0F) == 0)) {
      return;
    }
  }

  Entry = &mUsbTrace.Entry[mUsbTrace.Count % ARRAY_SIZE (mUsbTrace.Entry)];
  SetMem (Entry, sizeof (*Entry), 0xEE);
  Entry->Ms         = (UINT16)NowMs ();
  Entry->State      = (UINT8)mUsbStatus.State;
  Entry->Reason     = (UINT8)Reason;
  Entry->ActiveRole = mUsbActiveRole;
  Entry->BootRole   = mUsbBootRole;
  ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Entry->CcStatus, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &Entry->RoleControl, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, &Entry->TcpcControl, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &Entry->PowerStatus, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_ALERT, &Entry->Alert, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_CTRL, &Entry->Charger, 1);
  mUsbTrace.Count++;
}

STATIC
BOOLEAN
StopUsbPower (
  IN UINT32  Reason
  )
{
  TraceUsbStop (Reason);
  mUsbAttachCounter = GetPerformanceCounter ();
  mUsbStatus.State  = VITA_USB_PORT_SINK;
  mUsbStatus.Reason = Reason;
  // A DisplayPort partner goes with the 5 V it was running on.
  PdDpStop (&mDp, &mDpHw);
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

// The boost converter is on, or asked for.
STATIC
BOOLEAN
UsbBoostOn (
  VOID
  )
{
  UINT8  Value;

  return (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &Value, 1)) &&
          ((Value & SGM41542_OTG_ENABLE) != 0)) ||
         (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_STATUS, &Value, 1)) &&
          ((Value & SGM41542_BUS_STATE) == SGM41542_BUS_OTG));
}

// The boost converter was just turned off: wait until VBUS has run down,
// with the port controller's bleed resistor helping.
STATIC
VOID
WaitUsbVbusGone (
  VOID
  )
{
  UINTN    Elapsed;
  BOOLEAN  Present;
  BOOLEAN  Sourcing;

  UpdateUsbPowerRegister (HUSB311_ADDRESS, HUSB311_POWER_CTRL, 0, HUSB311_BLEED_DISCHARGE);
  for (Elapsed = 0; Elapsed < USB_VBUS_DRAIN_MS; Elapsed += USB_VBUS_DRAIN_STEP_MS) {
    if (!EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) && !Present) {
      break;
    }

    MicroSecondDelay (USB_VBUS_DRAIN_STEP_MS * 1000);
  }

  MicroSecondDelay (USB_VBUS_DRAIN_TAIL_MS * 1000);
  UpdateUsbPowerRegister (HUSB311_ADDRESS, HUSB311_POWER_CTRL, HUSB311_BLEED_DISCHARGE, 0);
}

// The OS is leaving S0, or the board is about to be powered off: Power
// Delivery off, the boost converter off, Rd on both CC pins, and no VBUS
// left on the connector from this end. A board that is powered off with
// its own 5 V still on the port starts again as if a charger had been
// plugged in (user's report, November 30, 2026). VBUS that the partner
// supplies is left alone: nothing here can take it away.
STATIC
VOID
PowerDownUsbPort (
  VOID
  )
{
  BOOLEAN  WasSourcing;
  UINT8    Role;

  WasSourcing = UsbBoostOn ();
  PdStop (FALSE);
  mPdPolled = FALSE;
  if (mUsbBootRole != 0) {
    // A power transition is not evidence that a faulted adapter was removed.
    StopUsbPower (VITA_USB_PORT_STOPPED);
  } else {
    PdDpStop (&mDp, &mDpHw);
    if (WasSourcing) {
      UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, SGM41542_OTG_ENABLE | SGM41542_KICK, 0);
    }

    if (!EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &Role, 1)) && (Role != HUSB311_ROLE_RD)) {
      WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RD, 1);
    }
  }

  if (WasSourcing) {
    WaitUsbVbusGone ();
  }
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
      MaintainSink (Present, Sourcing);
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
      if (Role != mUsbActiveRole) {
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
        // A DisplayPort partner's messages (HPD changes, a new contract).
        PdDpService (&mDp, &mDpHw);
      }

      break;

    case VITA_USB_PORT_SINK:
      MaintainSink (Present, Sourcing);
      // Keep the port in sink mode as long as an external supply is present.
      if (Present) {
        if (Sourcing || (mUsbStatus.Reason == VITA_USB_PORT_IO_ERROR)) {
          StopUsbPower (Sourcing ? mUsbStatus.Reason : VITA_USB_PORT_EXTERNAL_VBUS);
        } else {
          mUsbStatus.Reason = VITA_USB_PORT_EXTERNAL_VBUS;
        }
      } else if (NowMs () < mPdHoldSinkUntilMs) {
        // A Power Delivery source is cycling VBUS: stay a sink for it.
      } else if ((GetTimeInNanoSecond (Now - mUsbAttachCounter) >= USB_ROLE_WINDOW_NS) &&
                 StopUsbPower (mUsbStatus.Reason) &&
                 UpdateUsbPowerRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, HUSB311_PLUG_REVERSE,
                                         mUsbLookReversed ? HUSB311_PLUG_REVERSE : 0) &&
                 WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RP, 1))
      {
        // Look with the TCPC set for each way up in turn. A plug on
        // CC2 was seen in one boot and not in the next with the
        // orientation left at CC1 (traces of November 30, 2026).
        mUsbLookReversed = !mUsbLookReversed;
        mUsbStatus.State = VITA_USB_PORT_WAIT_RD;
      }

      break;

    case VITA_USB_PORT_WAIT_RD:
      if (Present) {
        StopUsbPower (VITA_USB_PORT_EXTERNAL_VBUS);
      } else if ((Role != 0) && !mUsbRequireUnplug) {
        // Either way up. The SuperSpeed lanes are set for the pin chosen
        // at boot, so a plug the other way round runs at USB 2.0 speed,
        // which uses the same two data pins in both orientations.
        //
        // Tell the TCPC which way up the plug is before Rp goes to that pin
        // alone, as the boot code does. Left at the boot orientation, a
        // plug the other way round read back as CC_STATUS 0x10 (nothing on
        // either pin, "presenting Rd") as soon as ROLE_CONTROL was 0x07,
        // and never qualified: a device worked one way up only (trace of
        // November 30, 2026).
        //
        mUsbActiveRole = Role;
        if (UpdateUsbPowerRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, HUSB311_PLUG_REVERSE,
                                    (Role == HUSB311_ROLE_CC2) ? HUSB311_PLUG_REVERSE : 0) &&
            WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, Role, 1) &&
            WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ALERT, HUSB311_CC_CHANGED, 2))
        {
          mUsbAttachCounter = Now;
          mUsbStatus.State = VITA_USB_PORT_QUALIFY;
        } else {
          StopUsbPower (VITA_USB_PORT_IO_ERROR);
        }
      } else if (GetTimeInNanoSecond (Now - mUsbAttachCounter) >= USB_ROLE_WINDOW_NS) {
        if (Role == 0) {
          // Nothing on either pin: the faulted device was unplugged.
          mUsbRequireUnplug = FALSE;
        }

        // Give a partner acting as a source its own opportunity to attach.
        StopUsbPower (mUsbStatus.Reason);
      }

      break;

    case VITA_USB_PORT_QUALIFY:
      if (Present || (Role != mUsbActiveRole)) {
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
          (StrCmp (Name, VITA_USB_PD_VARIABLE_NAME) == 0) ||
          (StrCmp (Name, VITA_USB_PORT_STOP_NAME) == 0));
}

STATIC
EFI_STATUS
GetUsbPortStatus (
  IN  BOOLEAN  Stop,
  IN  BOOLEAN  Pd,
  OUT UINT32   *Attributes OPTIONAL,
  IN OUT UINTN *Size,
  OUT VOID     *Data OPTIONAL
  )
{
  VITA_USB_PD_STATUS  Status;
  UINTN               Wanted;
  UINT64              Now;

  if (!mWindows || !EfiAtRuntime () || (mI2c == NULL)) {
    return EFI_NOT_FOUND;
  }

  if (Size == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  Wanted = Pd ? sizeof (VITA_USB_PD_STATUS) : sizeof (VITA_USB_PORT_STATUS);
  if (*Size < Wanted) {
    *Size = Wanted;
    return EFI_BUFFER_TOO_SMALL;
  }

  if (Data == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (InterlockedCompareExchange32 (&mUsbPollBusy, 0, 1) != 0) {
    return EFI_NOT_READY;
  }

  // All three names are synthetic. The stop request also uses GetVariable so
  // Windows never has to issue a nonvolatile firmware-variable write.
  if (Stop) {
    PowerDownUsbPort ();
  } else if (!Pd) {
    if (mPdPolled && (NowMs () - mPdLastPollMs < PD_POLLER_ALIVE_MS)) {
      // A second reader (the VitaUsbCPower service next to the vitausbc
      // driver) while the driver polls the other name: it only gets the
      // port's status. Treating it as the only poller ended every Power
      // Delivery contract within a second or two, with the source left at
      // 9 V and the charger held to 500 mA (November 30, 2026).
    } else {
      // The slow poll alone: Power Delivery cannot be kept up at this rate.
      PdStop (FALSE);
      mPdPolled = FALSE;
      MaintainUsbPower ();
    }
  } else {
    mPdPolled     = TRUE;
    Now           = NowMs ();
    mPdLastPollMs = Now;
    if ((mPd.State != PdOff) && (Now - mPdLastFullMs < PD_FULL_CHECK_MS)) {
      // Polled every few milliseconds: only the ALERT line is looked at,
      // and I2C is used when it says there is something to read.
      if (PdAlertAsserted ()) {
        PdService (&mPd, &mPdHw, Now);
      }
    } else if (mDp.Live && (mUsbStatus.State == VITA_USB_PORT_SOURCE) && (Now - mPdLastFullMs < PD_FULL_CHECK_MS)) {
      // The same for a DisplayPort partner this end supplies.
      if (PdAlertAsserted ()) {
        PdDpService (&mDp, &mDpHw);
      }
    } else {
      mPdLastFullMs = Now;
      MaintainUsbPower ();
    }
  }

  ZeroMem (&Status, sizeof (Status));
  CopyMem (&Status, &mUsbStatus, sizeof (mUsbStatus));
  if (Pd) {
    Status.Version = VITA_USB_PD_VERSION;
    if (mPd.State == PdReady) {
      Status.State = VITA_USB_PORT_PD_SINK;
    } else if (mPd.State != PdOff) {
      Status.State = VITA_USB_PORT_PD_WAIT;
    }

    Status.PdState    = (UINT32)mPd.State;
    Status.Millivolts = mPd.ContractMv;
    Status.Milliamps  = mPd.ContractMa;
    Status.Flags      = (mPd.DataHost ? VITA_USB_PD_FLAG_DATA_HOST : 0) |
                        (mPd.Flipped ? VITA_USB_PD_FLAG_FLIPPED : 0) |
                        (mDp.Live ? VITA_USB_PD_FLAG_DP_LIVE : 0) |
                        (mDp.Configured ? VITA_USB_PD_FLAG_DP : 0) |
                        (mDp.Hpd ? VITA_USB_PD_FLAG_DP_HPD : 0) |
                        (((UINT32)mDp.Step & 0xFU) << 8);
    Status.CapsSeen   = mPd.CapsSeen;
    Status.Contracts  = mPd.Contracts;
    // Both directions: the source's, and the one this end sends to a
    // source that stopped offering.
    Status.HardResets = mPd.HardResets + mPd.HardResetsSent;
    Status.TxFailures = mPd.TxFailures;
    Status.BusErrors  = mPd.BusErrors;
    if (mDp.Live) {
      Status.HardResets += mDp.HardResets;
      Status.TxFailures += mDp.TxFailures;
      Status.BusErrors  += mDp.BusErrors;
    }
  }

  CopyMem (Data, &Status, Wanted);
  InterlockedCompareExchange32 (&mUsbPollBusy, 1, 0);
  *Size = Wanted;
  if (Attributes != NULL) {
    *Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
  }

  return EFI_SUCCESS;
}

// Describe an MMIO range to the OS as needed by runtime services (the same
// steps as RkFvbRt.c).
STATIC
EFI_STATUS
RegisterRuntimeMmio (
  IN EFI_PHYSICAL_ADDRESS  Base,
  IN UINT64                Length
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;

  Status = gDS->AddMemorySpace (EfiGcdMemoryTypeMemoryMappedIo, Base, Length, EFI_MEMORY_UC | EFI_MEMORY_RUNTIME);
  if (Status == EFI_ACCESS_DENIED) {
    // Added already, maybe without the runtime capability.
    Status = gDS->GetMemorySpaceDescriptor (Base, &Descriptor);
    if (!EFI_ERROR (Status) && ((Descriptor.Capabilities & EFI_MEMORY_RUNTIME) == 0)) {
      Status = gDS->SetMemorySpaceCapabilities (
                      Base,
                      Length,
                      Descriptor.Capabilities | EFI_MEMORY_UC | EFI_MEMORY_RUNTIME
                      );
    }
  }

  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (Base, Length, EFI_MEMORY_UC | EFI_MEMORY_RUNTIME);
  }

  return Status;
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
  mLastCharge              = Telemetry->Charge;
  mLastChargeCounter       = GetPerformanceCounter ();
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

  if ((Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mUsbPortGuid) &&
      (StrCmp (Name, L"VitaProUsbCPortTrace") == 0))
  {
    if (!mWindows || !EfiAtRuntime ()) {
      return EFI_NOT_FOUND;
    }

    if (Size == NULL) {
      return EFI_INVALID_PARAMETER;
    }

    if ((*Size < sizeof (mUsbTrace)) || (Data == NULL)) {
      *Size = sizeof (mUsbTrace);
      return EFI_BUFFER_TOO_SMALL;
    }

    CopyMem (Data, &mUsbTrace, sizeof (mUsbTrace));
    *Size = sizeof (mUsbTrace);
    if (Attributes != NULL) {
      *Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
    }

    return EFI_SUCCESS;
  }

  //
  // Test aid (December 1, 2026): the charger's registers 0x00 to 0x0F as they
  // are now, for a Windows session in which the battery does not charge.
  // "CHG1", the 16 registers, register 0x09 (faults, cleared by reading) a
  // second time, the port controller's ROLE_CTRL, POWER_CTRL, CC_STATUS and
  // POWER_STATUS, then a bit per failed read.
  //
  // The charge limit as it is applied now: limit, holding (1: charging is
  // off because of it), the percentage it was judged on (0xFF: no reading),
  // 0, then the count of times charging was switched off for it.
  if ((Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mUsbPortGuid) &&
      (StrCmp (Name, VITA_CHARGE_LIMIT_NAME) == 0) && EfiAtRuntime ())
  {
    UINT8  State[8];

    if (!mWindows) {
      return EFI_NOT_FOUND;
    }

    if (Size == NULL) {
      return EFI_INVALID_PARAMETER;
    }

    if ((*Size < sizeof (State)) || (Data == NULL)) {
      *Size = sizeof (State);
      return EFI_BUFFER_TOO_SMALL;
    }

    State[0] = mChargeLimit;
    State[1] = mChargeHold ? 1 : 0;
    State[2] = (mLastChargeCounter != 0) ? (UINT8)(mLastCharge / 100U) : 0xFF;
    State[3] = 0;
    CopyMem (&State[4], &mChargeLimitStops, sizeof (UINT32));
    CopyMem (Data, State, sizeof (State));
    *Size = sizeof (State);
    if (Attributes != NULL) {
      *Attributes = EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
    }

    return EFI_SUCCESS;
  }

  if ((Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mUsbPortGuid) &&
      (StrCmp (Name, L"VitaProChargerRegs") == 0))
  {
    UINT8   Dump[36];
    UINT32  Errors;
    UINTN   Index;

    if (!mWindows || !EfiAtRuntime () || (mI2c == NULL)) {
      return EFI_NOT_FOUND;
    }

    if (Size == NULL) {
      return EFI_INVALID_PARAMETER;
    }

    if ((*Size < sizeof (Dump)) || (Data == NULL)) {
      *Size = sizeof (Dump);
      return EFI_BUFFER_TOO_SMALL;
    }

    ZeroMem (Dump, sizeof (Dump));
    Dump[0] = 'C';
    Dump[1] = 'H';
    Dump[2] = 'G';
    Dump[3] = '1';
    Errors  = 0;
    for (Index = 0; Index < 16; Index++) {
      if (EFI_ERROR (ReadRegister (SGM41542_ADDRESS, (UINT8)Index, &Dump[4 + Index], 1))) {
        Errors |= 1U << Index;
      }
    }

    if (EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_FAULT, &Dump[20], 1))) {
      Errors |= BIT16;
    }

    if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &Dump[21], 1))) {
      Errors |= BIT17;
    }

    if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, 0x1C, &Dump[22], 1))) {
      Errors |= BIT18;
    }

    if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Dump[23], 1))) {
      Errors |= BIT19;
    }

    CopyMem (&Dump[24], &Errors, sizeof (Errors));
    CopyMem (&Dump[28], &mChargeEnableFixes, sizeof (UINT32));
    CopyMem (&Dump[32], &mChargeInputFixes, sizeof (UINT32));
    CopyMem (Data, Dump, sizeof (Dump));
    *Size = sizeof (Dump);
    if (Attributes != NULL) {
      *Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
    }

    return EFI_SUCCESS;
  }

  if (IsUsbPortVariable (Name, Guid)) {
    return GetUsbPortStatus (
             StrCmp (Name, VITA_USB_PORT_STOP_NAME) == 0,
             StrCmp (Name, VITA_USB_PD_VARIABLE_NAME) == 0,
             Attributes,
             Size,
             Data
             );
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
  // The charge limit: taken here, and offered to the variable store so it
  // can outlast a power-off.  The store's answer does not matter to the
  // caller: the limit is in force either way.
  if ((Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mUsbPortGuid) &&
      (StrCmp (Name, VITA_CHARGE_LIMIT_NAME) == 0))
  {
    UINT8  Stored;

    if ((Size != 0) && (Data == NULL)) {
      return EFI_INVALID_PARAMETER;
    }

    Stored             = (Size >= 1) ? ChargeLimitValue (*(UINT8 *)Data) : 0;
    mChargeLimit       = Stored;
    mChargeLimitLoaded = TRUE;
    mChargeKeepCounter = 0;   // judged at the next poll, not two seconds on
    if (Stored == 0) {
      mChargeHold = FALSE;
      mSetVariable (Name, Guid, 0, 0, NULL);
    } else {
      mSetVariable (
        Name, Guid,
        EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
        sizeof (Stored), &Stored
        );
    }

    return EFI_SUCCESS;
  }

  if (IsTelemetryVariable (Name, Guid) || IsUsbPortVariable (Name, Guid)) {
    return EFI_WRITE_PROTECTED;
  }

  return mSetVariable (Name, Guid, Attributes, Size, Data);
}

// A shutdown through ResetSystem (the firmware's own menu, the UEFI Shell,
// an OS that powers off this way): take this end's 5 V off the port before
// the PMIC cuts power. Under an OS other than Windows the charger and the
// port controller belong to the OS and are left alone. Windows powers off
// through PSCI without coming here; for it the same steps run when its
// port driver asks for the stop (VitaProUsbCPortStop) on the way down.
STATIC
VOID
EFIAPI
UsbResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  UINTN    Tries;
  BOOLEAN  Locked;

  if ((ResetType == EfiResetShutdown) && (mI2c != NULL) && (!EfiAtRuntime () || mWindows)) {
    // A poll may be in progress on another processor: give it time to end.
    Locked = FALSE;
    for (Tries = 0; Tries < 100; Tries++) {
      if (InterlockedCompareExchange32 (&mUsbPollBusy, 0, 1) == 0) {
        Locked = TRUE;
        break;
      }

      MicroSecondDelay (1000);
    }

    PowerDownUsbPort ();
    if (Locked) {
      InterlockedCompareExchange32 (&mUsbPollBusy, 1, 0);
    }
  }

  mResetSystem (ResetType, ResetStatus, DataSize, ResetData);
}

// At the end of DXE, so that this wrapper is the outermost one: the RK806
// driver's, which cuts power, wrapped ResetSystem when it was loaded.
STATIC
VOID
EFIAPI
HookResetSystem (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_TPL  Tpl;

  gBS->CloseEvent (Event);
  Tpl              = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  mResetSystem     = gRT->ResetSystem;
  gRT->ResetSystem = UsbResetSystem;
  gRT->Hdr.CRC32   = 0;
  gBS->CalculateCrc32 (gRT, gRT->Hdr.HeaderSize, &gRT->Hdr.CRC32);
  gBS->RestoreTPL (Tpl);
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
    mUsbActiveRole   = Role;
    mUsbStatus.BootCc = (Role == HUSB311_ROLE_CC1) ? 1 : 2;
    if (RefreshUsbWatchdog (GetPerformanceCounter ())) {
      mUsbStatus.State = VITA_USB_PORT_SOURCE;
      mUsbLastSampleCounter = mUsbWatchdogCounter;
    } else {
      StopUsbPower (VITA_USB_PORT_IO_ERROR);
    }
  } else if ((mUsbBootRole == 0) &&
             !EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &RoleControl, 1)) &&
             (RoleControl == HUSB311_ROLE_RD) &&
             !EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) && Present && !Sourcing &&
             !EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, &Role, 1)))
  {
    //
    // The partner supplies VBUS (a powered hub or a charger) and UEFI set
    // the host up on it, for the orientation it left in TCPC_CONTROL. With
    // no host role recorded here, the port stayed a sink for good: a device
    // plugged in after the hub was taken away never got its 5 V (November
    // 30, 2026). Start as a sink with that orientation, as a parked port
    // does; the state machine offers Rp once the partner's VBUS is gone.
    //
    mUsbBootRole      = ((Role & HUSB311_PLUG_REVERSE) != 0) ? HUSB311_ROLE_CC2 : HUSB311_ROLE_CC1;
    mUsbActiveRole    = mUsbBootRole;
    mUsbStatus.BootCc = (mUsbBootRole == HUSB311_ROLE_CC1) ? 1 : 2;
    mUsbAttachCounter = GetPerformanceCounter ();
    mUsbStatus.State  = VITA_USB_PORT_SINK;
    mUsbStatus.Reason = VITA_USB_PORT_EXTERNAL_VBUS;
  }
}

//
// The charge screen (ChargeScreenDxe), before any OS: the battery for its
// display, and the charger and Power Delivery kept going the way Windows'
// vitausbc keeps them going through the fast-poll name.
//
STATIC BOOLEAN  mChargerSourcePresent;

STATIC
EFI_STATUS
EFIAPI
ChargerReadBattery (
  OUT VITA_BATTERY_TELEMETRY_V2  *Telemetry
  )
{
  if (EfiAtRuntime () || (mI2c == NULL)) {
    return EFI_NOT_READY;
  }

  if (Telemetry == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  return ReadTelemetry (Telemetry);
}

STATIC
EFI_STATUS
EFIAPI
ChargerService (
  OUT VITA_CHARGER_STATE  *State
  )
{
  EFI_STATUS  Status;
  UINT64      Now;
  BOOLEAN     Present;
  BOOLEAN     Sourcing;

  if (EfiAtRuntime () || (mI2c == NULL)) {
    return EFI_NOT_READY;
  }

  if (State == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (InterlockedCompareExchange32 (&mUsbPollBusy, 0, 1) != 0) {
    return EFI_NOT_READY;
  }

  Status    = EFI_SUCCESS;
  mPdPolled = TRUE;
  Now       = NowMs ();
  if ((mPd.State != PdOff) && (Now - mPdLastFullMs < PD_FULL_CHECK_MS)) {
    if (PdAlertAsserted ()) {
      PdService (&mPd, &mPdHw, Now);
    }
  } else {
    mPdLastFullMs = Now;
    Status        = ReadUsbVbus (&Present, &Sourcing);
    if (!EFI_ERROR (Status)) {
      mChargerSourcePresent = Present && !Sourcing;
      MaintainSink (Present, Sourcing);
    }
  }

  // Inside the hold, VBUS is away because the source is starting over.
  State->ExternalPower = mChargerSourcePresent || (Now < mPdHoldSinkUntilMs);
  State->PdMillivolts  = (mPd.State == PdReady) ? mPd.ContractMv : 0;
  State->PdMilliamps   = (mPd.State == PdReady) ? mPd.ContractMa : 0;
  InterlockedCompareExchange32 (&mUsbPollBusy, 1, 0);
  return Status;
}

STATIC
VOID
EFIAPI
ChargerStop (
  VOID
  )
{
  if (EfiAtRuntime () || (mI2c == NULL)) {
    return;
  }

  // As when Windows' poller stops: a contract in force lets the next
  // attachment restart the source once (PdStop).
  PdStop (FALSE);
  mPdPolled = FALSE;
  mPdGaveUp = FALSE;
}

STATIC VITA_CHARGER_PROTOCOL  mCharger = {
  VITA_CHARGER_REVISION,
  ChargerReadBattery,
  ChargerService,
  ChargerStop
};

STATIC
VOID
EFIAPI
ConvertPointers (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mI2c);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mGpio0);
  EfiConvertPointer (0, (VOID **)&mGetVariable);
  EfiConvertPointer (0, (VOID **)&mSetVariable);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mResetSystem);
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
  EFI_EVENT                              ResetEvent;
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

  Status = gBS->InstallProtocolInterface (&ImageHandle, &mUsbDpGuid, EFI_NATIVE_INTERFACE, &mUsbDp);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "Vita Pro USB-C: cannot install the DisplayPort protocol: %r\n", Status));
  }

  Status = gBS->InstallProtocolInterface (&ImageHandle, &mChargerGuid, EFI_NATIVE_INTERFACE, &mCharger);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "Vita Pro battery: cannot install the charger protocol: %r\n", Status));
  }

  // The HUSB311 ALERT line, for Power Delivery. Without the runtime
  // mapping the line cannot be read after ExitBootServices, and Power
  // Delivery stays off.
  if (!EFI_ERROR (RegisterRuntimeMmio (GPIO0_BASE, GPIO0_SIZE))) {
    GpioPinSetFunction (0, GPIO_PIN_PD1, 0);
    GpioPinSetDirection (0, GPIO_PIN_PD1, GPIO_PIN_INPUT);
    GpioPinSetPull (0, GPIO_PIN_PD1, GPIO_PIN_PULL_UP);
    mGpio0 = GPIO0_BASE;
  } else {
    DEBUG ((DEBUG_WARN, "Vita Pro USB-C: GPIO0 not mapped for runtime, no Power Delivery\n"));
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL, TPL_CALLBACK, HookResetSystem, NULL,
                  &gEfiEndOfDxeEventGroupGuid, &ResetEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "Vita Pro USB-C: no shutdown hook, 5 V may stay on the port at power-off: %r\n", Status));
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
