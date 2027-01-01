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
#include <Library/Rk3576UsbDpPhyLib.h>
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
#include "ChargeTemp.h"
#include "DpHotPlug.h"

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
// mA = raw * 1600 / Rsense (uOhm) for the CW2217. The vendor device tree says
// 2000 (cw,user_rsense), but that read 1.25x high against a USB power meter
// (December 12, 2026: input 4.7 W at a 2.0 W trickle, 17.1 W at a 16.1 W fast
// charge as the gauge put it; 1.22-1.34 for 93-85 % charger efficiency): the
// board's resistor is 2.5 mOhm, mA = raw * 1600 / 2500.
#define CW2217_CURRENT_MUL   16
#define CW2217_CURRENT_DIV   25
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
// And without Power Delivery, where the charge screen asks every 3 ms.
#define PD_OFF_CHECK_MS            50
// Messages answered in one read of the fast-poll name while ALERT stays low.
#define PD_ALERT_ROUNDS            3
// The ALERT bits the two engines act on (transmit results, received
// message, hard reset, receive overflow).
#define PD_ALERT_BITS              0x047CU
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
// The handover to Windows waits less for a source without Power Delivery.
// One at the default current is most likely that (a USB-A port or charger):
// the Hard Reset comes sooner. And a source that has it takes VBUS off
// within 35 ms of the Hard Reset.
#define DP_SINK_DEFAULT_MS         300
#define DP_SINK_VBUS_OFF_MS        300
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
// Charging by battery temperature (ChargeTemp.h).  The reading is the
// gauge's, taken by ReadTelemetry (Windows asks every 2 s); with none in
// the last minute the last band stays in force (ChargeTempPass).
STATIC CHARGE_TEMP_BAND         mTempBand = ChargeTempUnknown;
STATIC INT32                    mLastDeciCelsius;
STATIC UINT64                   mLastTempCounter;   // 0: no reading yet
STATIC UINT64                   mTempLookCounter;   // our own last look that failed
STATIC UINT32                   mTempStops;         // times charging was switched off for it
STATIC BOOLEAN                  mChargeInputSet;
// VBUS starts at 5 V: it was seen away since the last higher contract. Not
// known at power-on, where the source may still hold the 9 V of the last start.
STATIC BOOLEAN                  mVbusAt5V;
STATIC UINTN                    mGpio0;          // 0: the ALERT line cannot be read, no Power Delivery
STATIC PD_PORT                  mPd;
STATIC BOOLEAN                  mPdPolled;       // the OS reads the fast-poll name
STATIC VITA_USB_POLL_STATS      mPollStats = { VITA_USB_POLL_STATS_VERSION };
STATIC BOOLEAN                  mPdGaveUp;       // this charger made no offer
STATIC BOOLEAN                  mPdRestarted;    // Hard Reset was sent to this charger once
STATIC UINT64                   mPdAttachMs;
STATIC UINT64                   mPdHoldSinkUntilMs;
STATIC UINT64                   mPdLastFullMs;
STATIC UINT64                   mPdLastPollMs;   // the fast-poll name was last read
STATIC UINT32                   mPdAttachCaps;   // mPd.CapsSeen when this charger was attached
STATIC PD_DP_PORT               mDp;             // DisplayPort Alt Mode as the 5 V source
// The mode was asked for at ExitBootServices (setup option on, adapter on
// the port): a new attachment under the OS enters it again, on the same
// CC pin only (the USBDP PHY lanes and the AUX bias were set for that one).
STATIC BOOLEAN                  mDpWanted;
STATIC BOOLEAN                  mDpVconn;        // the boot attachment's other pin showed Ra
STATIC UINT32                   mDpReentries;
#define DP_REENTRY_LIMIT        6
// DisplayPort events in the USB-C trace (VitaProUsbCPortTrace).
#define USB_TRACE_DP_BOOT       0xD0   // entered at ExitBootServices
#define USB_TRACE_DP_REENTER    0xD1   // entered again after a new attachment under the OS
#define USB_TRACE_DP_HARD_RESET 0xD2   // the partner sent Hard Reset while in the mode
#define USB_TRACE_DP_LOST       0xD3   // the receiver went off (no contract) while in the mode
#define USB_TRACE_DP_SKIPPED    0xD4   // re-entry not tried: Reason 1 other orientation, 2 limit reached
// Hot-plug (DpHotPlug.h; off only with VitaProUsbcDpHotPlug 0).
#define USB_TRACE_DP_HOT_ENTER  0xD5   // entry tried for a new attachment: Reason as for 0xD0
#define USB_TRACE_DP_HOT_READY  0xD6   // lanes set, HPD high: Reason 1, or 2 after the PHY was brought up; | 0x10 on CC2
#define USB_TRACE_DP_HOT_WAIT   0xD7   // PHY not reset yet: Reason 1 HPD low too recently, 2 the DP controller transmits
#define USB_TRACE_DP_HOT_FAIL   0xD8   // no picture: Reason DP_HOT_FAIL_*
#define USB_TRACE_DP_HOT_DROP   0xD9   // HPD forced low: Reason 1 the port stopped, 2 the partner left the mode
#define USB_TRACE_DP_LAST       USB_TRACE_DP_HOT_DROP
#define DP_HOT_FAIL_LOCK        1      // the PHY did not lock for DP; USB is back as it was
#define DP_HOT_FAIL_PHY         2      // no lock either way: U3 port left off, no more PHY resets
#define DP_HOT_FAIL_VO1         3      // PD_VO1 did not power up (or PD_VOP is off)
#define DP_HOT_FAIL_USB_STATE   4      // the U3 port is on but not in a state the PHY may be reset under
#define DP_HOT_FAIL_WAITED      5      // the display driver kept the link running (DP_HOT_WAIT_MS)
#define DP_HOT_FAIL_LOST        6      // the partner left the mode before the lanes were set
#define DP_HOT_FAIL_REFCLK      7      // the PHY's reference clock is not 24 MHz
#define USB_TRACE_PHY_FLIP      0xE0   // SuperSpeed lanes for the other CC pin: Reason is USB_PHY_FLIP_*
//
// DisplayPort hot-plug (DpHotPlug.h), the VitaProUsbcDpHotPlug variable:
// one byte under the USB port GUID, read at EndOfDxe; 0 turns it off from
// that start on (absent, the default, it is on). Off, nothing more is mapped and
// every path is as before. On, a new attachment under the OS is offered
// DisplayPort whichever way up and whatever was there at boot (DpHotEnter),
// and replaces DpReenter.
//
STATIC BOOLEAN                  mDpHot;          // on, and every register block mapped
STATIC BOOLEAN                  mDpHotPending;   // the mode is configured, the lanes are not set yet
STATIC BOOLEAN                  mDpHotWaitTraced;
STATIC BOOLEAN                  mDpHotPhyBroken; // a bring-up for DP left the PHY without lock
STATIC UINT64                   mDpHotEnteredMs;
STATIC UINT64                   mDpHotLowMs;     // HPD was forced low; 0: not under the OS
STATIC BOOLEAN                  mUsbOtherRa;     // this attachment's other CC pin showed Ra
STATIC VITA_USB_DP_STATE        mDpState;        // VitaProUsbCDpState; Version 0 until read from the hardware
STATIC UINTN                    mCru;
STATIC UINTN                    mPmu;
STATIC UINTN                    mVo1Grf;
STATIC UINTN                    mDpCtl;
STATIC UINTN                    mGpio4;
STATIC UINTN                    mIocGpio4;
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

//
// The running note. The RK806 keeps the reason for the last start from off
// in ON_SOURCE through every restart, so after a start by the charger each
// restart looked like one more (the charge screen, December 15, 2026). The
// HYM8563's alarm registers, on this bus and used by nothing here, keep a
// note through a restart: set when Windows starts and at a restart, taken
// away at a shutdown. The alarm enable bits (bit 7, 1 = off) stay off in
// both values and the rest is valid BCD.
//
#define RUNNING_NOTE_ADDRESS   0x51
#define RUNNING_NOTE_REGISTER  0x09
#define RUNNING_NOTE_SIZE      4
#define RUNNING_NOTE_TRIES     3

STATIC CONST UINT8  mNoteRunning[RUNNING_NOTE_SIZE] = { 0xD2, 0x97, 0xA6, 0x85 };
STATIC CONST UINT8  mNoteOff[RUNNING_NOTE_SIZE]     = { 0x80, 0x80, 0x80, 0x80 };

STATIC
BOOLEAN
WriteRunningNote (
  IN BOOLEAN  Running
  )
{
  CONST UINT8             *Note;
  UINT8                   Data[RUNNING_NOTE_SIZE + 1];
  UINT8                   Check[RUNNING_NOTE_SIZE];
  EFI_I2C_REQUEST_PACKET  Request;
  UINTN                   Try;

  Note = Running ? mNoteRunning : mNoteOff;
  for (Try = 0; Try < RUNNING_NOTE_TRIES; Try++) {
    Data[0] = RUNNING_NOTE_REGISTER;
    CopyMem (&Data[1], Note, RUNNING_NOTE_SIZE);
    Request.OperationCount             = 1;
    Request.Operation[0].Flags         = 0;
    Request.Operation[0].LengthInBytes = sizeof (Data);
    Request.Operation[0].Buffer        = Data;
    if (!EFI_ERROR (mI2c->StartRequest (mI2c, RUNNING_NOTE_ADDRESS, &Request, NULL, NULL)) &&
        !EFI_ERROR (ReadRegister (RUNNING_NOTE_ADDRESS, RUNNING_NOTE_REGISTER, Check, sizeof (Check))) &&
        (CompareMem (Check, Note, sizeof (Check)) == 0))
    {
      return TRUE;
    }

    MicroSecondDelay (1000);
  }

  return FALSE;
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

// The cell's charge voltage and current (for the temperature band in
// force: 4.35 V and 3 A in the normal one), and the watchdog off. With the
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
         UpdateUsbPowerRegister (
           SGM41542_ADDRESS,
           SGM41542_VREG,
           SGM41542_VREG_MASK,
           (UINT8)(ChargeTempVreg (mTempBand) << 3)
           ) &&
         UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_ICHG, SGM41542_ICHG_MASK, (UINT8)ChargeTempIchg (mTempBand)) &&
         UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_TERM, SGM41542_ITERM_MASK, SGM41542_ITERM_300MA);
}

// Raise the input current limit to what a Type-C source advertises on CC:
// 1.5 A or 3 A at 5 V. A charger that advertises only default USB current
// but is no computer port (D+/D- open, an Apple-style divider or a DCP,
// by the charger's own detection) gets 2 A, as the vendor U-Boot gives it:
// the chip alone leaves an open-line charger at 500 mA, less than the
// charge screen uses, so the battery stopped at 99% overnight on one
// (December 18, 2026). A computer port (SDP, CDP) keeps the chip's limit.
// Never lowered here. The input voltage limit (4.5 V) still throttles a
// source that sags.
// FALSE: not settled yet, ask again at the next poll.
STATIC
BOOLEAN
SetChargeInput (
  VOID
  )
{
  UINT8  Bus;
  UINT8  Cc;
  UINT8  Level;
  UINT8  Input;
  UINT8  Want;

  // Register 0x0E bit 7 (the old "detection busy" test) reads 1 with a
  // charger attached for hours, so the detection result itself is the test.
  if (EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_STATUS, &Bus, 1)) ||
      ((Bus & SGM41542_BUS_STATE) == SGM41542_BUS_NONE) ||
      EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Cc, 1)) ||
      ((Cc & HUSB311_CC_LOOKING) != 0))
  {
    return FALSE;
  }

  Bus  &= SGM41542_BUS_STATE;
  Level = ((Cc & HUSB311_CC_AS_SINK) != 0) ? MAX (Cc & 3, (Cc >> 2) & 3) : 0;
  if (Level == HUSB311_SNK_3A) {
    // CC says nothing about a voltage left over from a dropped contract:
    // 2 A is what this end asks for at 9 V (PD_SINK_HV_MAX_MA).
    Want = mVbusAt5V ? SGM41542_IINDPM_3A : SGM41542_IINDPM_2A;
  } else if (Level == HUSB311_SNK_1A5) {
    Want = SGM41542_IINDPM_1A5;
  } else if ((Bus == SGM41542_BUS_UNKNOWN) || (Bus == SGM41542_BUS_NONSTD) || (Bus == SGM41542_BUS_DCP)) {
    Want = SGM41542_IINDPM_2A;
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

// The stored limit, read once before the OS starts.  The entry point calls
// this: until December 8, 2026 only the first charger poll did, and a boot
// with no adapter (no poll before ExitBootServices) started Windows with no
// limit until VitaControl sent it again.
STATIC
VOID
LoadChargeLimit (
  VOID
  )
{
  UINT8  Stored;
  UINTN  Size;

  if (mChargeLimitLoaded || EfiAtRuntime () || (mGetVariable == NULL)) {
    return;
  }

  mChargeLimitLoaded = TRUE;
  Size               = sizeof (Stored);
  if (!EFI_ERROR (mGetVariable (VITA_CHARGE_LIMIT_NAME, &mUsbPortGuid, NULL, &Size, &Stored)) &&
      (Size == sizeof (Stored)))
  {
    mChargeLimit = ChargeLimitValue (Stored);
  }
}

// Whether the limit says the battery must not be charged now.
STATIC
BOOLEAN
ChargeLimitHolds (
  VOID
  )
{
  LoadChargeLimit ();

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
EFI_STATUS
ReadTelemetry (
  OUT VITA_BATTERY_TELEMETRY_V2  *Telemetry
  );

STATIC
BOOLEAN
TempReadingFresh (
  VOID
  )
{
  return (mLastTempCounter != 0) &&
         (GetTimeInNanoSecond (GetPerformanceCounter () - mLastTempCounter) <= CHARGE_LIMIT_STALE_NS);
}

// The temperature band for this pass, and the charger's voltage and
// current set for it.  Returns whether the band lets the battery charge.
// Going back to 4.35 V from the hot band's 4.2 V, charging is switched off
// once: the charger ended its cycle at 4.2 V and starts a new one only when
// the cell falls 100 mV under the limit or charging is enabled afresh,
// which the caller's next pass does (counted with the enable fixes).
STATIC
BOOLEAN
ApplyChargeTemp (
  VOID
  )
{
  VITA_BATTERY_TELEMETRY_V2  Telemetry;
  UINT8                      Value;
  UINT8                      Vreg;
  UINT8                      Ichg;

  // Nobody asks for the battery (no battery driver, or the gauge failed):
  // look here, again after 10 s when that fails.  The charge limit uses
  // the same reading.
  if (!TempReadingFresh () &&
      ((mTempLookCounter == 0) ||
       (GetTimeInNanoSecond (GetPerformanceCounter () - mTempLookCounter) >= 10000000000ULL)))
  {
    mTempLookCounter = EFI_ERROR (ReadTelemetry (&Telemetry)) ? GetPerformanceCounter () : 0;
  }

  mTempBand = ChargeTempPass (mTempBand, mLastTempCounter != 0, TempReadingFresh (), mLastDeciCelsius);

  Vreg = (UINT8)(ChargeTempVreg (mTempBand) << 3);
  Ichg = (UINT8)ChargeTempIchg (mTempBand);
  if (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_ICHG, &Value, 1)) &&
      ((Value & SGM41542_ICHG_MASK) != Ichg))
  {
    WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_ICHG, (Value & (UINT8) ~SGM41542_ICHG_MASK) | Ichg, 1);
  }

  if (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_VREG, &Value, 1)) &&
      ((Value & SGM41542_VREG_MASK) != Vreg))
  {
    BOOLEAN  Raised;

    Raised = (Value & SGM41542_VREG_MASK) < Vreg;
    if (WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_VREG, (Value & (UINT8) ~SGM41542_VREG_MASK) | Vreg, 1) &&
        Raised &&
        !EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &Value, 1)) &&
        ((Value & SGM41542_OTG_ENABLE) == 0) && ((Value & SGM41542_CHARGE_ENABLE) != 0))
    {
      WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, Value & (UINT8) ~SGM41542_CHARGE_ENABLE, 1);
    }
  }

  return ChargeTempAllows (mTempBand) != 0;
}

STATIC
VOID
KeepCharging (
  VOID
  )
{
  UINT64   Now;
  UINT8    Value;
  UINT8    Want;
  UINT32   Milliamps;
  BOOLEAN  LimitHolds;
  BOOLEAN  TempAllows;

  Now = GetPerformanceCounter ();
  if ((mChargeKeepCounter != 0) && (GetTimeInNanoSecond (Now - mChargeKeepCounter) < 2000000000ULL)) {
    return;
  }

  mChargeKeepCounter = Now;
  TempAllows         = ApplyChargeTemp ();
  LimitHolds         = ChargeLimitHolds ();
  if (LimitHolds || !TempAllows) {
    if (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &Value, 1)) &&
        ((Value & SGM41542_OTG_ENABLE) == 0) && ((Value & SGM41542_CHARGE_ENABLE) != 0))
    {
      if (WriteUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, Value & (UINT8) ~SGM41542_CHARGE_ENABLE, 1)) {
        if (LimitHolds) {
          mChargeLimitStops++;
        } else {
          mTempStops++;
        }
      }
    }
  } else if (!EFI_ERROR (ReadRegister (SGM41542_ADDRESS, SGM41542_POWER, &Value, 1)) &&
             ((Value & SGM41542_OTG_ENABLE) == 0) && ((Value & SGM41542_CHARGE_ENABLE) == 0))
  {
    // Also the path by which a limit or a temperature stop lets go, and by
    // which a new cycle starts after the hot band: those count here too.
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
  mVbusAt5V = FALSE;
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

STATIC
VOID
WaitUsbVbusGone (
  VOID
  );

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
    WaitUsbVbusGone ();
  }
}

STATIC CONST PD_DP_HW  mDpHw = { PdRead, PdWrite, DpNowUs, DpDelayUs, DpVbusSet, NULL, 0, 0 };
// Under the OS, inside one poll: no VBUS cycle (the attachment is new, so
// the partner has not given up on Power Delivery) and no long wait for HPD
// (it comes later as an Attention, and the PHY's HPD is forced high from
// boot anyway). An adapter that answers takes a few hundred milliseconds;
// one that never answers costs about 1.5 s of offers, once per attachment.
STATIC CONST PD_DP_HW  mDpHwRuntime = { PdRead, PdWrite, DpNowUs, DpDelayUs, NULL, NULL, 1000, 0 };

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
  UINT64        RestartMs;
  UINT32        Seen;
  BOOLEAN       Restarted;
  BOOLEAN       VbusWentOff;
  BOOLEAN       DefaultPower;
  BOOLEAN       Present;
  BOOLEAN       Sourcing;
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

  *Flipped     = Cc2 != 0;
  DefaultPower = (Cc1 | Cc2) == HUSB311_SNK_DEFAULT;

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
  Restarted   = FALSE;
  VbusWentOff = FALSE;
  RestartMs   = 0;
  Seen        = mPd.CapsSeen;
  End         = Now + (DefaultPower ? DP_SINK_DEFAULT_MS : PD_SILENT_SOURCE_MS);
  Deadline    = Now + DP_SINK_TOTAL_MS;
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
      RestartMs    = Now;
      End          = Now + PD_RESTART_WAIT_MS;
    } else if (Restarted && !VbusWentOff) {
      VbusWentOff = !EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) && !Present;
      if (!VbusWentOff && (Now - RestartMs > DP_SINK_VBUS_OFF_MS)) {
        return FALSE;
      }
    }

    MicroSecondDelay (500);
  }

  // The USB host data role: only that end may ask a partner for its modes.
  Asked = FALSE;
  End   = NowMs () + DP_SINK_STEP_MS;
  while (!mPd.DataHost || (mPd.Pending != 0)) {
    Now = NowMs ();
    if ((mPd.State != PdReady) || mPd.DrSwapRefused || (Now > End)) {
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
VOID
TraceUsbEntry (
  IN UINT8  State,
  IN UINT8  Reason
  );

STATIC
UINT8
DpTraceReason (
  VOID
  );

// A latched CC_CHANGED alert from the mode's own work (VCONN going on to
// the other pin) would read as a detach at the first poll from the OS and
// drop the mode. Clear it only while the sink is still on the pin Rp is
// driven on, so a real detach in between is still seen by the CC check.
STATIC
VOID
ClearDpCcAlert (
  VOID
  )
{
  UINT8  Role;
  UINT8  RoleControl;

  if (!EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &RoleControl, 1)) &&
      !EFI_ERROR (ReadUsbCc (&Role)) && (Role != 0) && (Role == RoleControl))
  {
    WriteUsbPowerRegister (HUSB311_ADDRESS, HUSB311_ALERT, HUSB311_CC_CHANGED, 2);
  }
}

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
    mDpWanted = TRUE;
    mDpVconn  = Vconn;
    PdDpEnter (&mDp, &mDpHw, Vconn, VITA_USB_DP_SOURCE_MA);
    if (mDp.Configured) {
      ClearDpCcAlert ();
    }

    TraceUsbEntry (USB_TRACE_DP_BOOT, DpTraceReason ());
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
  UINT64   Now;
  UINT64   Since;
  BOOLEAN  Silent;
  UINT8    Cc;
  UINT8    Cc1;
  UINT8    Cc2;

  MaintainCharger (Present, Sourcing);
  if (!Present || Sourcing) {
    PdStop (!Sourcing);
    mPdGaveUp = FALSE;
    mVbusAt5V = TRUE;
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
    //
    // No offer since it was plugged in, or none any more and no contract: a
    // message was lost, and the source has stopped.
    //
    Silent = mPd.CapsSeen == mPdAttachCaps;
    Since  = Silent ? mPdAttachMs : mPd.StateSinceMs;
    if ((mPd.State == PdWaitCaps) && (Silent || (mPd.ContractMv == 0))) {
      if (!mPdRestarted && (Now - Since > (Silent ? PD_SILENT_SOURCE_MS : PD_RESTART_WAIT_MS)) && BatteryCanRideOut ()) {
        // A source that stopped offering before anything here listened
        // (it was plugged in during boot): ask it to start over, once.
        mPdRestarted       = TRUE;
        mPdHoldSinkUntilMs = Now + PD_HOLD_SINK_MS;
        PdHardReset (&mPd, &mPdHw, Now);
      } else if (Now - Since > PD_OFFER_WAIT_MS) {
        PdStop (FALSE);
        mPdGaveUp = TRUE;
        if (mPdRestarted) {
          // No answer to a Hard Reset either: a plain 5 V source.
          mVbusAt5V       = TRUE;
          mChargeInputSet = FALSE;
        }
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

/**
  May the USB-C port wait for Windows with its lanes set up and no 5 V from
  this side?  A charger in the port is no obstacle.
**/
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
         !EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) && !Sourcing;
}

STATIC
BOOLEAN
EFIAPI
HandoffParkedUsbPort (
  IN BOOLEAN  Flipped
  )
{
  BOOLEAN  Present;
  BOOLEAN  Sourcing;

  if (!CanParkUsbPort () || EFI_ERROR (ReadUsbVbus (&Present, &Sourcing))) {
    return FALSE;
  }

  if (mWindows) {
    //
    // With a charger in, the plug direction is the one Power Delivery talks
    // to it on.
    //
    if (!Present &&
        !UpdateUsbPowerRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, HUSB311_PLUG_REVERSE,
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
// Test aid: why the port last gave up on a device. One entry for every stop
// from the qualify, verify and source states, read from the OS as
// VitaProUsbCPortTrace (same GUID as the port status): a UINT32 count, then
// the newest 32 entries in a ring indexed by count % 32.
//
// DisplayPort events use the same entry with State >= 0xD0 (USB_TRACE_DP_*)
// and Reason = the PD_DP_STEP reached, plus 0x80 with HPD high and 0x40
// with VCONN on. In those entries BootRole is the pin assignment used
// ('C', 'D', 'E' or '-'), TcpcControl and Charger the partner's mode VDO
// bits 15:8 and 23:16 (the DFP_D and UFP_D pin assignments it offers). Time is in 10 ms units since the counter started (wraps
// after about 11 minutes), so a boot entry and a later drop can be ordered.
//
#pragma pack (1)
typedef struct {
  UINT16    Ms;          // NowMs () / 10, low word (10 ms units)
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
TraceUsbEntry (
  IN UINT8  State,
  IN UINT8  Reason
  )
{
  USB_STOP_TRACE  *Entry;

  Entry = &mUsbTrace.Entry[mUsbTrace.Count % ARRAY_SIZE (mUsbTrace.Entry)];
  SetMem (Entry, sizeof (*Entry), 0xEE);
  Entry->Ms         = (UINT16)(NowMs () / 10);
  Entry->State      = State;
  Entry->Reason     = Reason;
  Entry->ActiveRole = mUsbActiveRole;
  Entry->BootRole   = mUsbBootRole;
  ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Entry->CcStatus, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &Entry->RoleControl, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, &Entry->TcpcControl, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &Entry->PowerStatus, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_ALERT, &Entry->Alert, 1);
  ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_CTRL, &Entry->Charger, 1);
  if ((State >= USB_TRACE_DP_BOOT) && (State <= USB_TRACE_DP_LAST)) {
    Entry->BootRole    = (UINT8)mDp.PinName;
    Entry->TcpcControl = (UINT8)(mDp.ModeVdo >> 8);
    Entry->Charger     = (UINT8)(mDp.ModeVdo >> 16);
  }

  if (State >= USB_TRACE_DP_HOT_ENTER) {
    mDpState.LastEvent  = State;
    mDpState.LastReason = Reason;
  }

  mUsbTrace.Count++;
}

//
// "USB-C SuperSpeed either way up (test)" setup option (PcdUsbcSsFlip, off
// by default). The USBDP PHY's lanes are set for one CC pin when the OS
// starts (UsbHcdInitDxe); with the option on, a device found on the other
// pin gets the PHY brought up again for its side before its 5 V goes on.
//
// The Linux driver (phy-rockchip-usbdp.c) changes the orientation with the
// DWC3 host torn down: detach ends the host role, rockchip_u3phy_exit
// asserts every PHY reset, and the next attach runs rk_udphy_init with the
// new lane mux before dwc3 core init resets the PIPE interface. Windows'
// usbxhci cannot be told to let go of the controller, so here the PHY is
// reset under it, with what that driver does around a PHY it has to stop
// while the controller stays up (udphy_power_on's mode change, and
// udphy_status_check's "disable u3 port because udphy not ready"): the U3
// port is disabled in the USB GRF, which also moves the controller's
// clock from the PHY's PIPE clock to the USB2 PHY's. A SuperSpeed PORTSC
// read with no PIPE clock is a synchronous external abort (UsbHcd.c).
//
// Unproven on hardware. Windows owns the xHCI throughout: for the 25 ms
// to 250 ms this takes it sees a controller whose capability registers
// say one port fewer, and a SuperSpeed port whose link was reset.
//
#define USB_GRF_BASE                 0x2601E000U
#define USB_GRF_USB3OTG0_CON1        0x30
#define USB3OTG0_U3_PORT_EN          0x1100U
#define USB3OTG0_U3_PORT_DIS         0x0188U
#define USB_DRD0_GLOBALS_BASE        0x2300C000U   // DWC3 global registers
#define DWC3_GCTL                    0x110
#define DWC3_GCTL_PRTCAP_MASK        (BIT13 | BIT12)
#define DWC3_GCTL_PRTCAP_HOST        BIT12
#define DWC3_GUSB3PIPECTL            0x2C0
#define DWC3_GUSB3PIPECTL_PHYSOFTRST BIT31
#define DWC3_GUSB3PIPECTL_SUSPHY     BIT17
#define USB_PHY_LOCK_POLLS           500U          // x 200 us: the 100 ms Linux allows

#define USB_PHY_FLIP_DONE            1U   // lanes now follow the device's CC pin
#define USB_PHY_FLIP_RESTORED        2U   // no lock that way; the boot orientation is back (USB 2.0)
#define USB_PHY_FLIP_FAILED          3U   // no lock either way; U3 port left disabled, no more tries
#define USB_PHY_FLIP_DP              4U   // not tried: DisplayPort uses the PHY
#define USB_PHY_FLIP_NOT_LIVE        5U   // not tried: the OS was not given a live SuperSpeed port
#define USB_PHY_FLIP_REFCLK          6U   // not tried: the PHY's reference clock is not 24 MHz

STATIC BOOLEAN                 mUsbSsFlip;     // option on and every register block mapped
STATIC RK3576_USBDP_PHY_BASES  mUsbPhy;
STATIC UINTN                   mUsbGrf;
STATIC UINTN                   mUsbDrd0;

// The DWC3 core's PIPE side picks the PHY up again, as UsbHcdInitDxe does
// after a bring-up at ExitBootServices: SUSPHY off first (PHYSOFTRST with
// SUSPHY pending can deadlock), reset, then SUSPHY as it was.
STATIC
VOID
ResetUsbPipe (
  VOID
  )
{
  UINT32  Value;

  Value = MmioRead32 (mUsbDrd0 + DWC3_GUSB3PIPECTL);
  MmioWrite32 (mUsbDrd0 + DWC3_GUSB3PIPECTL, Value & ~(UINT32)DWC3_GUSB3PIPECTL_SUSPHY);
  MicroSecondDelay (1000);
  MmioWrite32 (mUsbDrd0 + DWC3_GUSB3PIPECTL,
               (Value & ~(UINT32)DWC3_GUSB3PIPECTL_SUSPHY) | DWC3_GUSB3PIPECTL_PHYSOFTRST);
  MicroSecondDelay (10000);
  MmioWrite32 (mUsbDrd0 + DWC3_GUSB3PIPECTL, Value & ~(UINT32)(DWC3_GUSB3PIPECTL_SUSPHY | DWC3_GUSB3PIPECTL_PHYSOFTRST));
  MicroSecondDelay (1000);
  MmioWrite32 (mUsbDrd0 + DWC3_GUSB3PIPECTL, Value & ~(UINT32)DWC3_GUSB3PIPECTL_PHYSOFTRST);
}

// The SuperSpeed port as the OS was given it: enabled in the GRF, the core
// a host with its PIPE side out of reset. The PLL is not asked: with the
// port empty Windows lets the core suspend the PHY, and the lock bits then
// read 0 (LCPLL done 0x3E with CON1 0x1100, GCTL host, trace of December 7,
// 2026); the bring-up resets the PHY and waits for lock with the port
// disabled, as at boot.
STATIC
BOOLEAN
UsbSsPortLive (
  VOID
  )
{
  return ((MmioRead32 (mUsbGrf + USB_GRF_USB3OTG0_CON1) & 0xFFFF) == USB3OTG0_U3_PORT_EN) &&
         ((MmioRead32 (mUsbDrd0 + DWC3_GCTL) & DWC3_GCTL_PRTCAP_MASK) == DWC3_GCTL_PRTCAP_HOST) &&
         ((MmioRead32 (mUsbDrd0 + DWC3_GUSB3PIPECTL) & DWC3_GUSB3PIPECTL_PHYSOFTRST) == 0);
}

// The USBDP PHY brought up again for Flip (DpLanes: with its DisplayPort
// half out of init reset) under the OS. UsbLive: the SuperSpeed port is
// live (UsbSsPortLive) and is taken off the PIPE clock around it, then its
// PIPE side reset; otherwise the U3 port is disabled and stays so. With no
// lock either way the PHY goes back to RestoreFlip / RestoreDp. Returns
// USB_PHY_FLIP_DONE, _RESTORED, _FAILED (no lock at all: the U3 port is
// left disabled) or _REFCLK (nothing touched).
STATIC
UINT8
RebuildUsbDpPhy (
  IN BOOLEAN  Flip,
  IN BOOLEAN  DpLanes,
  IN BOOLEAN  RestoreFlip,
  IN BOOLEAN  RestoreDp,
  IN BOOLEAN  UsbLive
  )
{
  EFI_STATUS  Status;
  UINTN       Attempt;
  UINT8       Result;
  UINT32      Pipe;

  Pipe = 0;
  if (UsbLive) {
    // The core must not hold the PHY suspended while it is brought up
    // (Linux keeps SUSPHY clear until its PHY init is done); put back
    // afterwards.
    Pipe = MmioRead32 (mUsbDrd0 + DWC3_GUSB3PIPECTL);
    MmioWrite32 (mUsbDrd0 + DWC3_GUSB3PIPECTL, Pipe & ~(UINT32)DWC3_GUSB3PIPECTL_SUSPHY);

    // U3 port off: the controller runs from the USB2 PHY's clock while the
    // USBDP PHY is in reset.
    MmioWrite32 (mUsbGrf + USB_GRF_USB3OTG0_CON1, (0xFFFFU << 16) | USB3OTG0_U3_PORT_DIS);
    MicroSecondDelay (1000);
  }

  // Every PHY reset asserted, tables, lane mux, resets released, PLL lock.
  // A second try as Linux does (a failed lock defers and probes again).
  Status = EFI_TIMEOUT;
  Result = USB_PHY_FLIP_DONE;
  for (Attempt = 0; (Attempt < 2) && (Status == EFI_TIMEOUT); Attempt++) {
    Status = Rk3576UsbDpPhyUsb3Bringup (&mUsbPhy, Flip, DpLanes, USB_PHY_LOCK_POLLS, NULL, NULL);
  }

  if (Status == EFI_UNSUPPORTED) {
    // Nothing was touched: the PLL is still locked as it was.
    Result = USB_PHY_FLIP_REFCLK;
  } else if (EFI_ERROR (Status)) {
    // Back to the way that locked before.
    Result = USB_PHY_FLIP_RESTORED;
    Status = Rk3576UsbDpPhyUsb3Bringup (&mUsbPhy, RestoreFlip, RestoreDp, USB_PHY_LOCK_POLLS, NULL, NULL);
    if (EFI_ERROR (Status)) {
      // No PIPE clock to give back. The U3 port stays disabled (USB 2.0
      // only until the next start).
      if (UsbLive) {
        MmioWrite32 (mUsbDrd0 + DWC3_GUSB3PIPECTL, Pipe);
      }

      return USB_PHY_FLIP_FAILED;
    }
  }

  if (UsbLive) {
    MmioWrite32 (mUsbGrf + USB_GRF_USB3OTG0_CON1, (0xFFFFU << 16) | USB3OTG0_U3_PORT_EN);
    if (Result != USB_PHY_FLIP_REFCLK) {
      ResetUsbPipe ();
    }

    MmioWrite32 (mUsbDrd0 + DWC3_GUSB3PIPECTL, Pipe & ~(UINT32)DWC3_GUSB3PIPECTL_PHYSOFTRST);
  }

  return Result;
}

STATIC
BOOLEAN
DpHotQuietNow (
  VOID
  );

STATIC
VOID
DpHotDrop (
  IN UINT8  Reason
  );

// A device on Role is about to get its 5 V. Call with VBUS off: nothing
// is enumerated on the controller then.
STATIC
VOID
FollowUsbPlug (
  IN UINT8  Role
  )
{
  BOOLEAN  Flip;
  UINT8    Result;

  if (!mUsbSsFlip || (Role == mUsbBootRole) ||
      ((Role != HUSB311_ROLE_CC1) && (Role != HUSB311_ROLE_CC2)))
  {
    return;
  }

  // The display driver runs the PHY's DisplayPort half. With hot-plug on,
  // only while it may still be using it (HPD high, or low too recently, or
  // the link transmitting): a screen plugged in again later is brought up
  // by DpHotService.
  if (mDpHot ? !DpHotQuietNow () : (mDpWanted || mDp.Live)) {
    TraceUsbEntry (USB_TRACE_PHY_FLIP, USB_PHY_FLIP_DP);
    return;
  }

  // Only a SuperSpeed port the OS was started with. A controller handed
  // over at USB 2.0 speed, or hidden, stays that way.
  if (!UsbSsPortLive ()) {
    TraceUsbEntry (USB_TRACE_PHY_FLIP, USB_PHY_FLIP_NOT_LIVE);
    // Which check said no: the entry's HUSB311 fields carry the registers
    // instead (CcStatus/RoleControl = USB3OTG0_CON1 low word, TcpcControl =
    // LCPLL done byte, PowerStatus = GCTL bits 15:8, Alert = GUSB3PIPECTL
    // bits 31:24).
    {
      USB_STOP_TRACE  *Entry;
      UINT32          Con1;

      Entry              = &mUsbTrace.Entry[(mUsbTrace.Count - 1) % ARRAY_SIZE (mUsbTrace.Entry)];
      Con1               = MmioRead32 (mUsbGrf + USB_GRF_USB3OTG0_CON1);
      Entry->CcStatus    = (UINT8)Con1;
      Entry->RoleControl = (UINT8)(Con1 >> 8);
      Entry->TcpcControl = (UINT8)MmioRead32 (mUsbPhy.Pma + CMN_ANA_LCPLL_DONE_OFFSET);
      Entry->PowerStatus = (UINT8)(MmioRead32 (mUsbDrd0 + DWC3_GCTL) >> 8);
      Entry->Alert       = (UINT8)(MmioRead32 (mUsbDrd0 + DWC3_GUSB3PIPECTL) >> 24);
    }

    return;
  }

  Flip   = Role == HUSB311_ROLE_CC2;
  Result = RebuildUsbDpPhy (Flip, FALSE, !Flip, FALSE, TRUE);
  if (Result == USB_PHY_FLIP_FAILED) {
    // The PHY is left alone from here on.
    mUsbSsFlip = FALSE;
    TraceUsbEntry (USB_TRACE_PHY_FLIP, USB_PHY_FLIP_FAILED);
    return;
  }

  if (Result == USB_PHY_FLIP_DONE) {
    mUsbBootRole      = Role;
    mUsbStatus.BootCc = Flip ? 2 : 1;
  }

  TraceUsbEntry (USB_TRACE_PHY_FLIP, Result);
}

STATIC
UINT8
DpTraceReason (
  VOID
  )
{
  return (UINT8)(((UINT32)mDp.Step & 0x0FU) | (mDp.Hpd ? 0x80U : 0) | (mDp.Vconn ? 0x40U : 0));
}

STATIC
VOID
TraceUsbStop (
  IN UINT32  Reason
  )
{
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

  TraceUsbEntry ((UINT8)mUsbStatus.State, (UINT8)Reason);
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
  // A DisplayPort partner goes with the 5 V it was running on, and with
  // hot-plug on its HPD with it.
  if (mDpHot) {
    DpHotDrop (1);
  }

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

// The partner's messages while in the mode, with Hard Resets and a lost
// receiver noted in the trace.
STATIC
VOID
ServiceDp (
  VOID
  )
{
  UINT32   HardResets;
  BOOLEAN  Live;

  HardResets = mDp.HardResets;
  Live       = mDp.Live;
  PdDpService (&mDp, &mDpHw);
  if (mDp.HardResets != HardResets) {
    TraceUsbEntry (USB_TRACE_DP_HARD_RESET, DpTraceReason ());
  } else if (Live && !mDp.Live) {
    TraceUsbEntry (USB_TRACE_DP_LOST, DpTraceReason ());
  }
}

// A sink just verified on the port under the OS. If DisplayPort was entered
// at boot, enter it again: an adapter that let go of CC for a moment (seen
// twice in the boot of December 4, 2026, about 18 s apart) is otherwise left
// on 5 V and USB with no picture until the next boot.
STATIC
VOID
DpReenter (
  VOID
  )
{
  if (!mDpWanted || mDp.Live) {
    return;
  }

  if (mUsbActiveRole != mUsbBootRole) {
    TraceUsbEntry (USB_TRACE_DP_SKIPPED, 1);
    return;
  }

  if (mDpReentries >= DP_REENTRY_LIMIT) {
    if (mDpReentries == DP_REENTRY_LIMIT) {
      TraceUsbEntry (USB_TRACE_DP_SKIPPED, 2);
      mDpReentries++;
    }

    return;
  }

  mDpReentries++;
  PdDpEnter (&mDp, &mDpHwRuntime, mDpVconn, VITA_USB_DP_SOURCE_MA);
  if (mDp.Configured) {
    ClearDpCcAlert ();
  }

  TraceUsbEntry (USB_TRACE_DP_REENTER, DpTraceReason ());
}

//
// DisplayPort hot-plug (DpHotPlug.h), unless the VitaProUsbcDpHotPlug
// variable is 0. The register blocks are those UsbHcd.c's
// Rk3576UsbDpDpEnable and the board library's UsbTypeCDpAltModeEnter use at
// boot, mapped for runtime at EndOfDxe (PrepareUsbDpHotPlug). Every write
// to the CRU, the PMU, the GRFs and GPIO4 is a write-masked one: nothing
// the OS's drivers keep in those registers is touched.
//
#define DP_CRU_BASE              0x27200000U
#define DP_CRU_GATE_CON67        0x90C
#define DP_CRU_GATE_CON68        0x910
#define DP_CRU_CLKSEL_CON161     0x584
#define DP_CRU_SOFTRST_CON68     0xB10
#define DP_CRU_SOFTRST_CON78     0xB38
#define DP_PMU_BASE              0x27380000U
#define DP_PMU_REQ               0x110
#define DP_PMU_ACK               0x120
#define DP_PMU_IDLE              0x128
#define DP_PMU_CLK_UNGATE        0x140
#define DP_PMU_PWR               0x210
#define DP_PMU_REPAIR_STATUS     0x570
#define DP_PD_VOP                BIT11
#define DP_PD_VO1_PWR            BIT14
#define DP_PD_VO1_REQ            BIT12
#define DP_PD_VO1_UNGATE         0x7000U
#define DP_VO1_GRF_BASE          0x26036000U     // SOC_CON0 at 0
#define DP_CTL_BASE              0x27E40000U     // the DW DP controller
#define DP_CTL_PHYIF_CTRL        0xA00
#define DP_CTL_PHYIF_XMIT        (0xFU << 8)     // a lane's transmitter on
#define DP_GPIO4_BASE            0x2AE40000U
#define DP_GPIO_SWPORT_DR_L      0x00
#define DP_GPIO_SWPORT_DDR_L     0x08
#define DP_SBU1_DC               BIT14           // GPIO4_B6 (sbu1-dc-gpios, UsbTypeC.c)
#define DP_SBU2_DC               BIT15           // GPIO4_B7 (sbu2-dc-gpios)
#define DP_IOC_GPIO4B_PAGE       0x26044000U     // IOC_GRF 0x26040000 + 0x4000
#define DP_IOC_GPIO4B_H          0x08C           // GPIO4B_IOMUX_SEL_H: B4 to B7, 4 bits each (GpioLib.c)
#define DP_PMA_DP_RSTN           0x038C

// PD_VO1 is up and the clocks for the VO1 GRF and the DP controller's
// registers are on: anything else and a register access there is a
// synchronous external abort.
STATIC
BOOLEAN
DpVo1Accessible (
  VOID
  )
{
  return ((MmioRead32 (mPmu + DP_PMU_REPAIR_STATUS) & DP_PD_VO1_PWR) != 0) &&
         ((MmioRead32 (mCru + DP_CRU_GATE_CON67) & BIT3) == 0) &&
         ((MmioRead32 (mCru + DP_CRU_GATE_CON68) & (BIT1 | BIT2)) == 0);
}

// The PHY's register interface is out of reset and clocked (PCLK_USBDPPHY,
// SRST_P_USBDPPHY): its PMA can be read.
STATIC
BOOLEAN
DpPhyReadable (
  VOID
  )
{
  return ((MmioRead32 (mUsbPhy.Pmu1Cru + 0x800) & UDPHY_PCLK_GATE) == 0) &&
         ((MmioRead32 (mUsbPhy.Pmu1Cru + 0xA00) & UDPHY_RST_PMA_APB) == 0);
}

// The display driver has the link running: its lanes' transmitters are on
// (it turns them off when it parks the link, dp.c MwDpPark).
STATIC
BOOLEAN
DpTransmitting (
  VOID
  )
{
  return DpVo1Accessible () && ((MmioRead32 (mDpCtl + DP_CTL_PHYIF_CTRL) & DP_CTL_PHYIF_XMIT) != 0);
}

STATIC
BOOLEAN
DpHotQuietNow (
  VOID
  )
{
  return DpHotQuiet (mDpState.Ready != 0, NowMs (), mDpHotLowMs, DpTransmitting ());
}

// The state the boot left, read once under the OS: UsbHcd forced HPD high
// when it entered the mode at ExitBootServices. Not before SetVirtualAddressMap:
// UsbHcd's ExitBootServices handler may not have run yet.
STATIC
BOOLEAN
DpHotInit (
  VOID
  )
{
  UINT32  Grf;

  if (!mDpHot || !EfiAtRuntime ()) {
    return FALSE;
  }

  if (mDpState.Version == 0) {
    mDpState.Version    = VITA_USB_DP_STATE_VERSION;
    mDpState.Generation = 1;
    mDpState.PinName    = (UINT8)mDp.PinName;
    mDpState.Step       = (UINT8)mDp.Step;
    if (DpVo1Accessible () && DpPhyReadable ()) {
      Grf = MmioRead32 (mVo1Grf);
      if ((Grf & (DP_HOT_GRF_HPD_SEL | DP_HOT_GRF_HPD_HIGH)) == (DP_HOT_GRF_HPD_SEL | DP_HOT_GRF_HPD_HIGH)) {
        mDpState.Ready = 1;
        mDpState.Cc    = DpHotPhySide (MmioRead32 (mUsbPhy.Pma + CMN_LANE_MUX_AND_EN_OFFSET));
      }
    }
  }

  return TRUE;
}

// The SBU lines' DC bias as the board library sets it at boot (UsbTypeC.c,
// phy-rockchip-usbdp.c rk_udphy_set_typec_default_mapping): Cc 1 sbu1 low
// and sbu2 high, Cc 2 the other way round, 0 both low (the orientation
// switch's "none").
STATIC
VOID
DpSetSbuBias (
  IN UINT8  Cc
  )
{
  UINT32  Level;

  Level = (Cc == 2) ? DP_SBU1_DC : ((Cc == 1) ? DP_SBU2_DC : 0);
  MmioWrite32 (mGpio4 + DP_GPIO_SWPORT_DR_L, DP_HOT_HIWORD (DP_SBU1_DC | DP_SBU2_DC, Level));
  MmioWrite32 (mGpio4 + DP_GPIO_SWPORT_DDR_L, DP_HOT_HIWORD (DP_SBU1_DC | DP_SBU2_DC, DP_SBU1_DC | DP_SBU2_DC));
  MmioWrite32 (mIocGpio4 + DP_IOC_GPIO4B_H, DP_HOT_HIWORD (0xFF00U, 0));   // B6, B7: GPIO
}

STATIC
BOOLEAN
DpPmuWait (
  IN UINT32  Offset,
  IN UINT32  Mask,
  IN UINT32  Expected
  )
{
  UINTN  Us;

  for (Us = 0; Us < 10000; Us += 10) {
    if ((MmioRead32 (mPmu + Offset) & Mask) == Expected) {
      return TRUE;
    }

    MicroSecondDelay (10);
  }

  return FALSE;
}

// UsbHcd.c Rk3576Vo1PowerOn: PD_VO1 up under PD_VOP, which the display
// driver keeps on.
STATIC
BOOLEAN
DpVo1PowerOn (
  VOID
  )
{
  if ((MmioRead32 (mPmu + DP_PMU_REPAIR_STATUS) & DP_PD_VOP) == 0) {
    return FALSE;
  }

  if ((MmioRead32 (mPmu + DP_PMU_REPAIR_STATUS) & DP_PD_VO1_PWR) != 0) {
    return TRUE;
  }

  MmioWrite32 (mPmu + DP_PMU_CLK_UNGATE, DP_HOT_HIWORD (DP_PD_VO1_UNGATE, DP_PD_VO1_UNGATE));
  MmioWrite32 (mPmu + DP_PMU_PWR, DP_HOT_HIWORD (DP_PD_VO1_PWR, 0));
  if (!DpPmuWait (DP_PMU_REPAIR_STATUS, DP_PD_VO1_PWR, DP_PD_VO1_PWR)) {
    MmioWrite32 (mPmu + DP_PMU_CLK_UNGATE, DP_HOT_HIWORD (DP_PD_VO1_UNGATE, 0));
    return FALSE;
  }

  MmioWrite32 (mPmu + DP_PMU_REQ, DP_HOT_HIWORD (DP_PD_VO1_REQ, 0));
  if (!DpPmuWait (DP_PMU_ACK, DP_PD_VO1_REQ, 0) || !DpPmuWait (DP_PMU_IDLE, DP_PD_VO1_REQ, 0)) {
    return FALSE;
  }

  MmioWrite32 (mPmu + DP_PMU_CLK_UNGATE, DP_HOT_HIWORD (DP_PD_VO1_UNGATE, 0));
  return TRUE;
}

// UsbHcd.c Rk3576UsbDpDpEnable for the side Flip, then the SBU bias, the
// 10 ms mainline waits before AUX is used (rk_udphy_dp_phy_power_on), and
// HPD high. The PHY must be up for this side with its DP half out of init
// reset (DpHotPhyReady).
STATIC
BOOLEAN
DpLanesOn (
  IN BOOLEAN  Flip
  )
{
  MmioWrite32 (mCru + DP_CRU_GATE_CON67, DP_HOT_HIWORD (BIT1 | BIT2 | BIT3 | BIT15, 0));
  MmioWrite32 (mCru + DP_CRU_GATE_CON68, DP_HOT_HIWORD (BIT0 | BIT1 | BIT2 | BIT4 | BIT5, 0));
  MmioWrite32 (mCru + DP_CRU_CLKSEL_CON161, DP_HOT_HIWORD (0xFF, 73));
  if (!DpVo1PowerOn ()) {
    return FALSE;
  }

  MmioWrite32 (mCru + DP_CRU_SOFTRST_CON68, DP_HOT_HIWORD (BIT0, 0));
  MmioWrite32 (mCru + DP_CRU_SOFTRST_CON78, DP_HOT_HIWORD (BIT1 | BIT2, 0));
  MmioAndThenOr32 (mUsbPhy.Pma + CMN_LANE_MUX_AND_EN_OFFSET, ~(UINT32)DP_HOT_EN_MASK, DpHotLaneEnables (Flip));
  MmioWrite32 (mVo1Grf, DP_HOT_HIWORD (DP_HOT_GRF_LANES_MASK, DpHotGrfLanes (Flip)));
  MmioWrite32 (mVo1Grf, DP_HOT_HIWORD (DP_HOT_GRF_HPD_SEL | DP_HOT_GRF_HPD_HIGH, DP_HOT_GRF_HPD_SEL));
  DpSetSbuBias (Flip ? 2 : 1);
  MicroSecondDelay (10000);
  MmioWrite32 (mVo1Grf, DP_HOT_HIWORD (DP_HOT_GRF_HPD_SEL | DP_HOT_GRF_HPD_HIGH, DP_HOT_GRF_HPD_SEL | DP_HOT_GRF_HPD_HIGH));
  return TRUE;
}

// HPD low: the screen it was set up for is gone (Reason 1) or left the
// mode (Reason 2). The display driver sees Generation move and parks.
STATIC
VOID
DpHotDrop (
  IN UINT8  Reason
  )
{
  if (!DpHotInit ()) {
    return;
  }

  mDpHotPending = FALSE;
  if (mDpState.Ready == 0) {
    return;
  }

  if (DpVo1Accessible ()) {
    MmioWrite32 (mVo1Grf, DP_HOT_HIWORD (DP_HOT_GRF_HPD_SEL | DP_HOT_GRF_HPD_HIGH, DP_HOT_GRF_HPD_SEL));
  }

  DpSetSbuBias (0);
  mDpState.Ready = 0;
  mDpState.Generation++;
  mDpHotLowMs = MAX (NowMs (), 1);
  TraceUsbEntry (USB_TRACE_DP_HOT_DROP, Reason);
}

// Once per poll while an attachment in DisplayPort mode waits for its
// lanes, and to notice a partner that left the mode (a Hard Reset).
STATIC
VOID
DpHotService (
  VOID
  )
{
  BOOLEAN        Flip;
  BOOLEAN        Ready;
  BOOLEAN        Rebuilt;
  UINT8          Side;
  UINT8          Result;
  UINT32         DpRstn;
  DP_HOT_ACTION  Action;

  if (!DpHotInit ()) {
    return;
  }

  if (!mDpHotPending) {
    if ((mDpState.Ready != 0) && !mDp.Configured) {
      DpHotDrop (2);
    }

    return;
  }

  if (!mDp.Configured) {
    mDpHotPending = FALSE;
    TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_LOST);
    return;
  }

  Flip   = mUsbActiveRole == HUSB311_ROLE_CC2;
  Ready  = DpPhyReadable () &&
           DpHotPhyReady (
             MmioRead32 (mUsbPhy.Pma + CMN_LANE_MUX_AND_EN_OFFSET),
             MmioRead32 (mUsbPhy.Pma + DP_PMA_DP_RSTN),
             MmioRead32 (mUsbPhy.Pma + CMN_ANA_LCPLL_DONE_OFFSET),
             Flip
             );
  Action = DpHotNext (Ready, NowMs (), mDpHotEnteredMs, mDpHotLowMs, DpTransmitting ());
  if (Action == DpHotWait) {
    if (!mDpHotWaitTraced) {
      mDpHotWaitTraced = TRUE;
      TraceUsbEntry (USB_TRACE_DP_HOT_WAIT, DpTransmitting () ? 2 : 1);
    }

    return;
  }

  mDpHotPending = FALSE;
  if (Action == DpHotGiveUp) {
    TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_WAITED);
    return;
  }

  Rebuilt = FALSE;
  if (Action == DpHotRebuild) {
    if (mDpHotPhyBroken) {
      TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_PHY);
      return;
    }

    // As FollowUsbPlug, with the PHY's DP half out of reset too. The U3
    // port must be either live (taken off the PIPE clock around it) or
    // off; anything in between is not reset under Windows' usbxhci.
    if (!UsbSsPortLive () &&
        ((MmioRead32 (mUsbGrf + USB_GRF_USB3OTG0_CON1) & 0xFFFF) != USB3OTG0_U3_PORT_DIS))
    {
      TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_USB_STATE);
      return;
    }

    Side   = DpPhyReadable () ? DpHotPhySide (MmioRead32 (mUsbPhy.Pma + CMN_LANE_MUX_AND_EN_OFFSET)) : 0;
    DpRstn = DpPhyReadable () ? MmioRead32 (mUsbPhy.Pma + DP_PMA_DP_RSTN) : 0;
    mDpState.PhyRebuilds++;
    Result = RebuildUsbDpPhy (
               Flip,
               TRUE,
               (Side != 0) ? (Side == 2) : !Flip,
               (DpRstn & DP_HOT_DP_INIT_RSTN) != 0,
               UsbSsPortLive ()
               );
    if (Result == USB_PHY_FLIP_REFCLK) {
      TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_REFCLK);
      return;
    }

    if (Result == USB_PHY_FLIP_FAILED) {
      mDpHotPhyBroken = TRUE;
      mUsbSsFlip      = FALSE;
      TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_PHY);
      return;
    }

    if (Result != USB_PHY_FLIP_DONE) {
      TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_LOCK);
      return;
    }

    // SuperSpeed follows this side now too.
    mUsbBootRole      = mUsbActiveRole;
    mUsbStatus.BootCc = Flip ? 2 : 1;
    Rebuilt           = TRUE;
  }

  if (!DpLanesOn (Flip)) {
    TraceUsbEntry (USB_TRACE_DP_HOT_FAIL, DP_HOT_FAIL_VO1);
    return;
  }

  mDpState.Ready = 1;
  mDpState.Cc    = Flip ? 2 : 1;
  mDpState.Generation++;
  TraceUsbEntry (USB_TRACE_DP_HOT_READY, (UINT8)((Rebuilt ? 2 : 1) | (Flip ? 0x10 : 0)));
}

// A sink just verified on the port under the OS, with hot-plug on: offer
// it DisplayPort, whichever way up it is and whatever was there at boot.
// Fewer offers than at boot (DP_HOT_CAPS_TRIES): this runs for every
// device, and one that never asks for power (a USB stick) costs about
// 0.6 s of them, once per attachment.
#define DP_HOT_CAPS_TRIES  4
STATIC CONST PD_DP_HW  mDpHwHot = { PdRead, PdWrite, DpNowUs, DpDelayUs, NULL, NULL, 1000, DP_HOT_CAPS_TRIES };

STATIC
VOID
DpHotEnter (
  VOID
  )
{
  if (!DpHotInit ()) {
    return;
  }

  mDpHotPending    = FALSE;
  mDpHotWaitTraced = FALSE;
  mDpState.Entries++;
  PdDpEnter (&mDp, &mDpHwHot, mUsbOtherRa, VITA_USB_DP_SOURCE_MA);
  mDpState.PinName = (UINT8)mDp.PinName;
  mDpState.Step    = (UINT8)mDp.Step;
  if (mDp.Configured) {
    ClearDpCcAlert ();
    mDpHotEnteredMs = NowMs ();
    mDpHotPending   = TRUE;
  }

  TraceUsbEntry (USB_TRACE_DP_HOT_ENTER, DpTraceReason ());
  DpHotService ();
}

STATIC
VOID
MaintainUsbPower (
  VOID
  )
{
  BOOLEAN     Verified;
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

  // A concurrent RTC transaction may briefly own I2C6, or one read fails.
  // Without a sample VBUS stays on for USB_I2C_BUSY_LIMIT_NS at most, and
  // no new attachment is qualified.
  if (EFI_ERROR (Status) &&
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
      } else if (EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ALERT, &Alert, 1)) &&
                 EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ALERT, &Alert, 1)))
      {
        StopUsbPower (VITA_USB_PORT_IO_ERROR);
      } else if ((Alert & HUSB311_CC_CHANGED) != 0) {
        // Requalify even if CC returned to the same state between polls.
        StopUsbPower (VITA_USB_PORT_CC_CHANGED);
      } else if ((Elapsed >= USB_WATCHDOG_REFRESH_NS) && !RefreshUsbWatchdog (Now)) {
        StopUsbPower (VITA_USB_PORT_IO_ERROR);
      } else {
        Verified          = (mUsbStatus.State == VITA_USB_PORT_VERIFY);
        mUsbStatus.State  = VITA_USB_PORT_SOURCE;
        mUsbStatus.Reason = VITA_USB_PORT_OK;
        if (Verified && mDpHot) {
          // A new attachment has its 5 V: DisplayPort, whichever way up.
          DpHotEnter ();
        } else if (Verified) {
          // A new attachment has its 5 V: DisplayPort again if it was on.
          DpReenter ();
        } else {
          // A DisplayPort partner's messages (HPD changes, a new contract).
          ServiceDp ();
          if (mDpHot) {
            DpHotService ();
          }
        }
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
        // Test: look with the TCPC set for each way up in turn. A plug on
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
        if (mDpHot) {
          // Ra on the other pin: a cable or adapter powered from VCONN.
          // Only seen now, while Rp is on both pins.
          UINT8  Cc;

          mUsbOtherRa = !EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Cc, 1)) &&
                        ((((Role == HUSB311_ROLE_CC1) ? (Cc >> 2) : Cc) & 3) == HUSB311_CC_RA);
        }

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
        } else if (EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) || Present) {
          StopUsbPower (Present ? VITA_USB_PORT_EXTERNAL_VBUS : VITA_USB_PORT_IO_ERROR);
        } else {
          // SuperSpeed lanes for this side of the plug, before the 5 V
          // (setup option, off by default: nothing happens here).
          FollowUsbPlug (mUsbActiveRole);
          if (!UpdateUsbPowerRegister (SGM41542_ADDRESS, SGM41542_POWER, 0, SGM41542_OTG_ENABLE | SGM41542_KICK)) {
            StopUsbPower (VITA_USB_PORT_IO_ERROR);
          } else {
            mUsbWatchdogCounter = Now;
            mUsbStatus.State    = VITA_USB_PORT_VERIFY;
          }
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
          (StrCmp (Name, VITA_USB_PORT_STOP_NAME) == 0) ||
          (StrCmp (Name, VITA_USB_PORT_STOP_ON_NAME) == 0));
}

STATIC
EFI_STATUS
GetUsbPortStatus (
  IN  BOOLEAN  Stop,
  IN  BOOLEAN  StayOn,
  IN  BOOLEAN  Pd,
  OUT UINT32   *Attributes OPTIONAL,
  IN OUT UINTN *Size,
  OUT VOID     *Data OPTIONAL
  )
{
  VITA_USB_PD_STATUS  Status;
  UINTN               Wanted;
  UINT64              Now;
  UINTN               Round;
  BOOLEAN             Engine;
  BOOLEAN             Quiet;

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
    // The note goes only when the driver says Windows is switching off.
    // It used to go at every stop, with ResetSystem setting it again at a
    // restart: that write is refused when the reset catches another
    // processor inside a request on this bus (the battery, or the clock's
    // ACPI code holding the hardware lock), and the restart then ended on
    // the charge screen (December 22 and 23, 2026).
    WriteRunningNote (StayOn);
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
    mPollStats.Reads++;
    Engine = (mPd.State != PdOff) ||
             (mDp.Live && (mUsbStatus.State == VITA_USB_PORT_SOURCE));
    if (Engine && PdAlertAsserted ()) {
      // A message, or the result of one sent: answered first, whatever
      // else is due, because the partner waits 24 ms at most. A second
      // one that came meanwhile holds the line low without a new edge.
      mPollStats.AlertLow++;
      for (Round = 0; (Round < PD_ALERT_ROUNDS) && PdAlertAsserted (); Round++) {
        // Again only after a round that had something to act on: a line
        // that something else holds low costs one read, not three.
        if (mPd.State != PdOff) {
          PdService (&mPd, &mPdHw, Now);
          if (!mPd.Worked) {
            break;
          }
        } else if (mDp.Live && (mUsbStatus.State == VITA_USB_PORT_SOURCE)) {
          ServiceDp ();
          if ((mDp.LastAlert & PD_ALERT_BITS) == 0) {
            break;
          }
        } else {
          break;
        }
      }
    }

    // Everything else (VBUS, CC, the charger, the engine's own time
    // limits) every PD_FULL_CHECK_MS at most; a driver that reads only
    // on the ALERT interrupt and once a second gets it on the slow read.
    if ((Now - mPdLastFullMs >= (Engine ? PD_FULL_CHECK_MS : PD_OFF_CHECK_MS)) || (!Engine && PdAlertAsserted ())) {
      mPdLastFullMs = Now;
      mPollStats.FullChecks++;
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
    // For a driver on the ALERT interrupt (VitaUsbPort.h). Quiet: every
    // time limit here has run out or been met, so the next thing to do
    // is announced by the line.
    if (mPd.State != PdOff) {
      Quiet = PdQuiet (&mPd) && (NowMs () >= mPdHoldSinkUntilMs);
    } else {
      Quiet = mDp.Live && mDp.Configured && !mDpHotPending &&
              (mUsbStatus.State == VITA_USB_PORT_SOURCE);
    }

    if ((mPd.State != PdOff) || mDp.Live) {
      if (Quiet) {
        Status.Flags |= VITA_USB_PD_FLAG_QUIET;
      }

      if (PdAlertAsserted ()) {
        // More to do, or low for a reason the last read could not act
        // on: then the line says nothing, and the driver goes by time.
        mPollStats.LeftLow++;
        if ((mPd.State != PdOff) ? mPd.Worked : ((mDp.LastAlert & PD_ALERT_BITS) != 0)) {
          Status.Flags |= VITA_USB_PD_FLAG_ALERT;
        } else {
          Status.Flags |= VITA_USB_PD_FLAG_HELD;
        }
      }
    }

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
  mLastTempCounter         = mLastChargeCounter;
  mLastDeciCelsius         = (INT32)Gauge[CW2217_TEMP - CW2217_VCELL] * 5 - 400;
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

  // DisplayPort hot-plug state (VitaUsbPort.h VITA_USB_DP_STATE): only
  // with the option on. Reads nothing but the boot's HPD, once.
  if ((Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mUsbPortGuid) &&
      (StrCmp (Name, VITA_USB_DP_STATE_NAME) == 0))
  {
    if (!mWindows || !mDpHot || !EfiAtRuntime ()) {
      return EFI_NOT_FOUND;
    }

    if (Size == NULL) {
      return EFI_INVALID_PARAMETER;
    }

    if ((*Size < sizeof (mDpState)) || (Data == NULL)) {
      *Size = sizeof (mDpState);
      return EFI_BUFFER_TOO_SMALL;
    }

    if (InterlockedCompareExchange32 (&mUsbPollBusy, 0, 1) != 0) {
      return EFI_NOT_READY;
    }

    DpHotInit ();
    CopyMem (Data, &mDpState, sizeof (mDpState));
    InterlockedCompareExchange32 (&mUsbPollBusy, 1, 0);
    *Size = sizeof (mDpState);
    if (Attributes != NULL) {
      *Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
    }

    return EFI_SUCCESS;
  }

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
  // the temperature band and its stops, then the count of times charging
  // was switched off for the limit.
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
    // The temperature band (CHARGE_TEMP_BAND: 0 normal, 1 cold, 2 hot,
    // 3 below 0 C and 4 at 60 C or more, both not charging, 5 no reading
    // since the start) in the low half, its stops (up to 15) in the high
    // half.
    State[3] = (UINT8)((UINT8)mTempBand | (MIN (mTempStops, 15U) << 4));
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

  if ((Name != NULL) && (Guid != NULL) && CompareGuid (Guid, &mUsbPortGuid) &&
      (StrCmp (Name, VITA_USB_POLL_STATS_NAME) == 0))
  {
    if (!mWindows || !EfiAtRuntime ()) {
      return EFI_NOT_FOUND;
    }

    if (Size == NULL) {
      return EFI_INVALID_PARAMETER;
    }

    if ((*Size < sizeof (mPollStats)) || (Data == NULL)) {
      *Size = sizeof (mPollStats);
      return EFI_BUFFER_TOO_SMALL;
    }

    mPollStats.LastAlert = (mPd.State != PdOff) ? mPd.LastAlert : mDp.LastAlert;
    CopyMem (Data, &mPollStats, sizeof (mPollStats));
    *Size = sizeof (mPollStats);
    if (Attributes != NULL) {
      *Attributes = EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS;
    }

    return EFI_SUCCESS;
  }

  if (IsUsbPortVariable (Name, Guid)) {
    return GetUsbPortStatus (
             (StrCmp (Name, VITA_USB_PORT_STOP_NAME) == 0) ||
             (StrCmp (Name, VITA_USB_PORT_STOP_ON_NAME) == 0),
             StrCmp (Name, VITA_USB_PORT_STOP_ON_NAME) == 0,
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

  if ((mI2c != NULL) && (!EfiAtRuntime () || mWindows)) {
    // A poll may be in progress on another processor: give it time to end.
    Locked = FALSE;
    for (Tries = 0; Tries < 100; Tries++) {
      if (InterlockedCompareExchange32 (&mUsbPollBusy, 0, 1) == 0) {
        Locked = TRUE;
        break;
      }

      MicroSecondDelay (1000);
    }

    if (ResetType == EfiResetShutdown) {
      PowerDownUsbPort ();
    }

    WriteRunningNote (ResetType != EfiResetShutdown);
    if (Locked) {
      InterlockedCompareExchange32 (&mUsbPollBusy, 1, 0);
    }
  }

  mResetSystem (ResetType, ResetStatus, DataSize, ResetData);
}

// At the end of DXE, so that this wrapper is the outermost one: the RK806
// driver's, which cuts power, wrapped ResetSystem when it was loaded.
// EndOfDxe, with the variable store up: the "USB-C SuperSpeed either way
// up (test)" option. Off, nothing is mapped and FollowUsbPlug does nothing.
// The USBDP PHY, the USB GRF and DRD0's globals for runtime, once.
STATIC
BOOLEAN
MapUsbPhy (
  VOID
  )
{
  if (mUsbPhy.Pma != 0) {
    return TRUE;
  }

  if (EFI_ERROR (RegisterRuntimeMmio (RK3576_PMU1CRU_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (RK3576_PMU0_GRF_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (RK3576_USBDPPHY_GRF_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (RK3576_UDPHY_BASE, RK3576_UDPHY_SIZE)) ||
      EFI_ERROR (RegisterRuntimeMmio (USB_GRF_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (USB_DRD0_GLOBALS_BASE, 0x1000)))
  {
    return FALSE;
  }

  mUsbPhy.Pmu1Cru     = RK3576_PMU1CRU_BASE;
  mUsbPhy.Pmu0Grf     = RK3576_PMU0_GRF_BASE;
  mUsbPhy.UsbDpPhyGrf = RK3576_USBDPPHY_GRF_BASE;
  mUsbPhy.Pma         = RK3576_UDPHY_PMA;
  mUsbGrf             = USB_GRF_BASE;
  mUsbDrd0            = USB_DRD0_GLOBALS_BASE;
  return TRUE;
}

STATIC
VOID
PrepareUsbSsFlip (
  VOID
  )
{
  if (PcdGet8 (PcdUsbcSsFlip) == 0) {
    return;
  }

  if (!MapUsbPhy ()) {
    DEBUG ((DEBUG_WARN, "Vita Pro USB-C: PHY registers not mapped for runtime, SuperSpeed stays one way up\n"));
    return;
  }

  mUsbSsFlip = TRUE;
  DEBUG ((DEBUG_INFO, "Vita Pro USB-C: SuperSpeed follows the plug under the OS (test option)\n"));
}

// EndOfDxe, with the variable store up. DisplayPort hot-plug (DpHotPlug.h)
// is on since it ran on the handheld (December 8, 2026); only a
// VitaProUsbcDpHotPlug variable holding 0 turns it off (no setup option and
// no VitaControl switch sets it: a way out for a dock that misbehaves).
STATIC
VOID
PrepareUsbDpHotPlug (
  VOID
  )
{
  UINT8  On;
  UINTN  Size;

  Size = sizeof (On);
  if ((mGetVariable != NULL) &&
      !EFI_ERROR (mGetVariable (VITA_USB_DP_HOT_PLUG_NAME, &mUsbPortGuid, NULL, &Size, &On)) &&
      (Size == sizeof (On)) && (On == 0))
  {
    return;
  }

  if (!MapUsbPhy () ||
      EFI_ERROR (RegisterRuntimeMmio (DP_CRU_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (DP_PMU_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (DP_VO1_GRF_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (DP_CTL_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (DP_GPIO4_BASE, 0x1000)) ||
      EFI_ERROR (RegisterRuntimeMmio (DP_IOC_GPIO4B_PAGE, 0x1000)))
  {
    DEBUG ((DEBUG_WARN, "Vita Pro USB-C: DisplayPort hot-plug: registers not mapped for runtime\n"));
    return;
  }

  mCru      = DP_CRU_BASE;
  mPmu      = DP_PMU_BASE;
  mVo1Grf   = DP_VO1_GRF_BASE;
  mDpCtl    = DP_CTL_BASE;
  mGpio4    = DP_GPIO4_BASE;
  mIocGpio4 = DP_IOC_GPIO4B_PAGE;
  mDpHot    = TRUE;
  DEBUG ((DEBUG_INFO, "Vita Pro USB-C: DisplayPort follows the plug under the OS (VitaProUsbcDpHotPlug)\n"));
}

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
  PrepareUsbSsFlip ();
  PrepareUsbDpHotPlug ();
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
  UINTN    Look;
  UINT8    Role;
  UINT8    RoleControl;
  BOOLEAN  Present;
  BOOLEAN  Sourcing;

  mWindows = Context->OsType == ExitBootServicesOsWindows;
  if (!mWindows || (mI2c == NULL)) {
    return;
  }

  WriteRunningNote (TRUE);

  // Keep the xHCI PHY mapping chosen by UEFI. Only an already-powered
  // connection can establish which orientation that mapping supports.
  // Up to three looks: after one failed or odd reading the port would stay
  // without its 5 V and unwatched until a restart.
  for (Look = 0; Look < 3; Look++) {
    if (Look != 0) {
      if (!EFI_ERROR (ReadUsbCc (&Role)) && (Role == 0) &&
          !EFI_ERROR (ReadUsbVbus (&Present, &Sourcing)) && !Present)
      {
        break;    // nothing plugged in
      }

      MicroSecondDelay (10000);
    }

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

      break;
    }

    if (mUsbBootRole != 0) {
      break;    // a parked port or a dock, set up before
    }

    if (!EFI_ERROR (ReadRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, &RoleControl, 1)) &&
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
      break;
    }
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
  if (Now - mPdLastFullMs < ((mPd.State != PdOff) ? PD_FULL_CHECK_MS : PD_OFF_CHECK_MS)) {
    if ((mPd.State != PdOff) && PdAlertAsserted ()) {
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

STATIC
BOOLEAN
EFIAPI
ChargerWasRunning (
  VOID
  )
{
  STATIC BOOLEAN  Known;
  STATIC BOOLEAN  Running;
  UINT8           Note[RUNNING_NOTE_SIZE];
  UINTN           Try;

  if (Known) {
    return Running;
  }

  if (EfiAtRuntime () || (mI2c == NULL)) {
    return FALSE;
  }

  Known = TRUE;
  for (Try = 0; Try < RUNNING_NOTE_TRIES; Try++) {
    if (!EFI_ERROR (ReadRegister (RUNNING_NOTE_ADDRESS, RUNNING_NOTE_REGISTER, Note, sizeof (Note)))) {
      Running = CompareMem (Note, mNoteRunning, sizeof (Note)) == 0;
      // What was found, readable from the OS (no NVRAM write).
      mSetVariable (
        L"VitaRunningNote", &mUsbPortGuid,
        EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
        sizeof (Note), Note
        );
      break;
    }

    MicroSecondDelay (1000);
  }

  WriteRunningNote (FALSE);
  return Running;
}

STATIC
EFI_STATUS
EFIAPI
ChargerReadInput (
  OUT UINT32  *LimitMilliamps,
  OUT UINT8   *AtLimit
  )
{
  EFI_STATUS  Status;
  UINT8       Limit;
  UINT8       Input;

  if (EfiAtRuntime () || (mI2c == NULL)) {
    return EFI_NOT_READY;
  }

  Status = ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT, &Limit, 1);
  if (!EFI_ERROR (Status)) {
    Status = ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT_STATUS, &Input, 1);
  }

  if (!EFI_ERROR (Status)) {
    *LimitMilliamps = 100 + 100 * (UINT32)(Limit & SGM41542_IINDPM_MASK);
    *AtLimit        = Input & (VITA_CHARGER_AT_CURRENT_LIMIT | VITA_CHARGER_AT_VOLTAGE_LIMIT);
  }

  return Status;
}

STATIC VITA_CHARGER_PROTOCOL  mCharger = {
  VITA_CHARGER_REVISION,
  ChargerReadBattery,
  ChargerService,
  ChargerStop,
  ChargerWasRunning,
  ChargerReadInput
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
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mUsbPhy.Pmu1Cru);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mUsbPhy.Pmu0Grf);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mUsbPhy.UsbDpPhyGrf);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mUsbPhy.Pma);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mUsbGrf);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mUsbDrd0);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mCru);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mPmu);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mVo1Grf);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mDpCtl);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mGpio4);
  EfiConvertPointer (EFI_OPTIONAL_PTR, (VOID **)&mIocGpio4);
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
  LoadChargeLimit ();
  gRT->GetVariable = GetVariable;
  gRT->SetVariable = SetVariable;
  gRT->Hdr.CRC32 = 0;
  gBS->CalculateCrc32 (gRT, gRT->Hdr.HeaderSize, &gRT->Hdr.CRC32);
  return EFI_SUCCESS;
}
