// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <Library/DebugLib.h>
#include <Library/GpioLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/RockchipPlatformLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/I2cMaster.h>
#include <Protocol/RockchipI2cMasterProtocol.h>
#include <Soc.h>

#include "../../Include/VitaUsbPower.h"
#include "../../Include/VitaUsbDp.h"

#define HUSB311_POWER_MONITOR 0x90
#define HUSB311_MONITOR_ON    (BIT0 | BIT1)


#define ATTACH_POLL_MS       10
#define TCPC_INIT_TIMEOUT_MS 100
#define ATTACH_DEBOUNCE_MS   120
#define ATTACH_TIMEOUT_MS    250
#define BOOST_TIMEOUT_MS     120

#define CW221X_ADDRESS        0x64
#define CW221X_CHIP_ID        0x00
#define CW221X_EXPECTED_ID    0xA0
#define CW221X_VCELL          0x02

typedef struct {
  UINTN                OperationCount;
  EFI_I2C_OPERATION    Operation[2];
} TYPE_C_I2C_REQUEST;

STATIC EFI_I2C_MASTER_PROTOCOL  *mI2c;
STATIC EFI_EVENT                mCableEvent;
STATIC USB_TYPEC_ORIENTATION    mOrientation;
STATIC UINTN                    mWatchdogPolls;
STATIC UINTN                    mCableMisses;     // samples in a row without the device or VBUS
STATIC UINT8                    mOtherCc;        // the pin without Rd, as last sampled with Rp on both
STATIC BOOLEAN                  mSinkOtherRa;    // the attached sink's other pin showed Ra
STATIC USB_TYPEC_ORIENTATION    mDockOrientation; // DisplayPort entered with the partner supplying VBUS
STATIC USB_TYPEC_ORIENTATION    mPoweredOrientation; // host with the partner supplying VBUS (a powered hub)
STATIC EFI_GUID                 mUsbDpGuid = VITA_USB_DP_PROTOCOL_GUID;

VOID
EFIAPI
I2cIomux (
  UINT32 Id
  )
{
  if (Id == 0) {
    // Synaptics touch on I2C0 M1. Select GPLL/6, matching the ACPI bclk.
    MmioWrite32 (PMU1CRU_BASE + 0x318, (BIT7 | BIT8) << 16);
    MmioWrite32 (PMU1CRU_BASE + 0x814, (BIT1 | BIT2) << 16);
    GpioPinSetFunction (0, GPIO_PIN_PC1, 9);
    GpioPinSetFunction (0, GPIO_PIN_PC2, 9);
    return;
  }

  if (Id == 1) {
    // RK806 on I2C1 M0, including when returning from a warm Linux boot.
    GpioPinSetFunction (0, GPIO_PIN_PB2, 11);
    GpioPinSetFunction (0, GPIO_PIN_PB3, 11);
    MmioWrite32 (CRU_CLKSEL_CON (57), (BIT0 | BIT1) << 16);
    MmioWrite32 (CRU_CLKGATE_CON (12), (BIT0 | BIT12) << 16);
    return;
  }

  if (Id == 2) {
    // ICM-42607-P on I2C2 M0. Use the same GPLL/6 clock as I2C0/I2C1.
    GpioPinSetFunction (0, GPIO_PIN_PB7, 9);
    GpioPinSetFunction (0, GPIO_PIN_PC0, 9);
    MmioWrite32 (CRU_CLKSEL_CON (57), (BIT2 | BIT3) << 16);
    MmioWrite32 (CRU_CLKGATE_CON (12), (BIT1 | BIT13) << 16);
    return;
  }

  if (Id != VITA_POWER_I2C_BUS) {
    return;
  }

  // I2C6 M3 uses GPIO4_C6/C7. The board has external pull-ups.
  GpioPinSetFunction (4, GPIO_PIN_PC6, 11);
  GpioPinSetFunction (4, GPIO_PIN_PC7, 11);
  MmioWrite32 (0x2604A148, 0xF0000000);
  MmioWrite32 (CRU_CLKSEL_CON (57), (BIT11 | BIT10) << 16); // 200 MHz
  MmioWrite32 (CRU_CLKGATE_CON (12), BIT5 << 16);
  MmioWrite32 (CRU_CLKGATE_CON (13), BIT1 << 16);
}

STATIC
BOOLEAN
ReadRegister (
  IN  UINTN  Address,
  IN  UINT8  Register,
  OUT UINT8  *Value,
  IN  UINTN  Length
  )
{
  TYPE_C_I2C_REQUEST  Request = {
    2, { { 0, 1, &Register }, { I2C_FLAG_READ, Length, Value } }
  };

  return !EFI_ERROR (mI2c->StartRequest (
                          mI2c, Address, (EFI_I2C_REQUEST_PACKET *)&Request, NULL, NULL
                          )) && (Request.Operation[1].LengthInBytes == Length);
}

STATIC
BOOLEAN
WriteRegister (
  IN UINTN  Address,
  IN UINT8  Register,
  IN UINT8  Value
  )
{
  UINT8                   Data[] = { Register, Value };
  EFI_I2C_REQUEST_PACKET  Request = { 1, { { 0, sizeof (Data), Data } } };

  return !EFI_ERROR (mI2c->StartRequest (mI2c, Address, &Request, NULL, NULL)) &&
         (Request.Operation[0].LengthInBytes == sizeof (Data));
}

STATIC
BOOLEAN
UpdateRegister (
  IN UINTN  Address,
  IN UINT8  Register,
  IN UINT8  Clear,
  IN UINT8  Set
  )
{
  UINT8  Value;

  return ReadRegister (Address, Register, &Value, 1) &&
         WriteRegister (Address, Register, (Value & ~Clear) | Set);
}

STATIC
USB_TYPEC_ORIENTATION
ReadOrientation (
  VOID
  )
{
  UINT8  Status;
  UINT8  Cc1;
  UINT8  Cc2;

  if (!ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Status, 1) ||
      ((Status & (HUSB311_CC_LOOKING | HUSB311_CC_AS_SINK)) != 0))
  {
    return UsbTypeCOrientationUnknown;
  }

  // ROLE_CTRL is fixed to Rp while sampling. Accept one Rd, with either
  // open or the cable's Ra on the other pin. Reject debug accessories.
  Cc1 = Status & 3;
  Cc2 = (Status >> 2) & 3;
  if ((Cc1 == HUSB311_CC_RD) && (Cc2 < HUSB311_CC_RD)) {
    mOtherCc = Cc2;
    return UsbTypeCOrientationNormal;
  }

  if ((Cc2 == HUSB311_CC_RD) && (Cc1 < HUSB311_CC_RD)) {
    mOtherCc = Cc1;
    return UsbTypeCOrientationReverse;
  }

  return UsbTypeCOrientationUnknown;
}

STATIC
BOOLEAN
WaitForTcpc (
  VOID
  )
{
  UINTN  Elapsed;
  UINT8  Power;

  for (Elapsed = 0; Elapsed < TCPC_INIT_TIMEOUT_MS; Elapsed += ATTACH_POLL_MS) {
    if (ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &Power, 1) &&
        ((Power & HUSB311_INITIALIZING) == 0))
    {
      return TRUE;
    }

    MicroSecondDelay (ATTACH_POLL_MS * 1000);
  }

  return FALSE;
}

STATIC
BOOLEAN
VbusIsUnpowered (
  VOID
  )
{
  UINT8  Power;
  UINT8  Input;

  // Check both the TCPC comparator and the charger's input detector.
  return ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &Power, 1) &&
         ((Power & (HUSB311_MONITOR_READY | HUSB311_VBUS_PRESENT)) == BIT3) &&
         ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT_STATUS, &Input, 1) &&
         ((Input & SGM41542_VBUS_GOOD) == 0);
}

/*
 * A powered hub (or a dock that does no Power Delivery) feeds VBUS into
 * this port and shows Rp on one CC pin, so the port is the power sink. Its
 * USB data lines still expect a host here: the mouse on such a hub worked
 * in the UEFI menus and vanished in Windows, because the controller was
 * only handed over when this end supplied the 5 V (November 30, 2026).
 *
 * With Rd on both pins, the pin that sees the partner's Rp gives the plug's
 * orientation for the SuperSpeed lanes. If VBUS is there and neither pin
 * settles on one Rp (a cable with no CC wire), the normal orientation is
 * used: USB 2.0 devices do not depend on it. The boost converter stays off.
 */
STATIC
USB_TYPEC_ORIENTATION
ReadPoweredOrientation (
  VOID
  )
{
  UINTN                  Elapsed;
  UINTN                  StableMs;
  USB_TYPEC_ORIENTATION  Previous;
  USB_TYPEC_ORIENTATION  Current;
  UINT8                  Status;
  UINT8                  Power;
  UINT8                  Input;
  UINT8                  Cc1;
  UINT8                  Cc2;

  // The partner must really be supplying VBUS: both detectors readable,
  // and at least one of them seeing it.
  if (!ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &Power, 1) ||
      !ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT_STATUS, &Input, 1) ||
      ((Power & HUSB311_INITIALIZING) != 0) ||
      (((Power & HUSB311_VBUS_PRESENT) == 0) && ((Input & SGM41542_VBUS_GOOD) == 0)))
  {
    return UsbTypeCOrientationUnknown;
  }

  Previous = UsbTypeCOrientationUnknown;
  StableMs = 0;
  for (Elapsed = 0; Elapsed < ATTACH_TIMEOUT_MS; Elapsed += ATTACH_POLL_MS) {
    MicroSecondDelay (ATTACH_POLL_MS * 1000);
    Current = UsbTypeCOrientationUnknown;
    if (ReadRegister (HUSB311_ADDRESS, HUSB311_CC_STATUS, &Status, 1) &&
        ((Status & HUSB311_CC_LOOKING) == 0) &&
        ((Status & HUSB311_CC_AS_SINK) != 0))
    {
      Cc1 = Status & 3;
      Cc2 = (Status >> 2) & 3;
      if ((Cc1 != 0) && (Cc2 == 0)) {
        Current = UsbTypeCOrientationNormal;
      } else if ((Cc2 != 0) && (Cc1 == 0)) {
        Current = UsbTypeCOrientationReverse;
      }
    }

    if (Current != Previous) {
      Previous = Current;
      StableMs = 0;
    } else if (Current != UsbTypeCOrientationUnknown) {
      StableMs += ATTACH_POLL_MS;
      if (StableMs >= ATTACH_DEBOUNCE_MS) {
        return Current;
      }
    }
  }

  DEBUG ((DEBUG_INFO, "Vita Pro USB-C: VBUS from the partner but no single Rp, assuming CC1\n"));
  return UsbTypeCOrientationNormal;
}

STATIC
USB_TYPEC_ORIENTATION
WaitForSink (
  VOID
  )
{
  UINTN                   Elapsed;
  UINTN                   StableMs;
  USB_TYPEC_ORIENTATION   Previous;
  USB_TYPEC_ORIENTATION   Current;

  Previous = UsbTypeCOrientationUnknown;
  StableMs = 0;
  for (Elapsed = 0; Elapsed < ATTACH_TIMEOUT_MS; Elapsed += ATTACH_POLL_MS) {
    MicroSecondDelay (ATTACH_POLL_MS * 1000);
    if (!VbusIsUnpowered ()) {
      DEBUG ((DEBUG_INFO, "Vita Pro USB-C: VBUS changed while waiting for a sink\n"));
      break;
    }

    Current = ReadOrientation ();
    if (Current != Previous) {
      Previous = Current;
      StableMs = 0;
    } else if (Current != UsbTypeCOrientationUnknown) {
      StableMs += ATTACH_POLL_MS;
      if (StableMs >= ATTACH_DEBOUNCE_MS) {
        return Current;
      }
    }
  }

  return UsbTypeCOrientationUnknown;
}

STATIC
BOOLEAN
UsbBoostIsOn (
  VOID
  )
{
  UINT8  Status;
  UINT8  Power;

  return ReadRegister (SGM41542_ADDRESS, SGM41542_STATUS, &Status, 1) &&
         ((Status & SGM41542_BUS_STATE) == SGM41542_BUS_OTG) &&
         ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &Power, 1) &&
         ((Power & (HUSB311_MONITOR_READY | HUSB311_VBUS_PRESENT)) == (BIT3 | BIT2));
}

STATIC
BOOLEAN
KickUsbBoostWatchdog (
  VOID
  )
{
  return UpdateRegister (SGM41542_ADDRESS, SGM41542_POWER, 0, SGM41542_KICK);
}

STATIC
BOOLEAN
StopUsbHost (
  VOID
  )
{
  mOrientation   = UsbTypeCOrientationUnknown;
  mWatchdogPolls = 0;
  mCableMisses   = 0;
  if (!UpdateRegister (SGM41542_ADDRESS, SGM41542_POWER, SGM41542_OTG_ENABLE | SGM41542_KICK, 0)) {
    DEBUG ((DEBUG_ERROR, "Vita Pro USB-C: cannot clear OTG, waiting for watchdog\n"));
    return FALSE;
  }

  return WriteRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RD);
}

STATIC
VOID
EFIAPI
CheckUsbCable (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (mOrientation == UsbTypeCOrientationUnknown) {
    return;
  }

  //
  // Twice in a row (200 ms apart): one sample can be a failed read.
  //
  if ((ReadOrientation () == mOrientation) && UsbBoostIsOn ()) {
    mCableMisses = 0;
  } else if (++mCableMisses >= 2) {
    mCableMisses = 0;
    DEBUG ((DEBUG_INFO, "Vita Pro USB-C: sink detached or VBUS lost\n"));
    StopUsbHost ();
    return;
  }

  if (++mWatchdogPolls == 50) {
    mWatchdogPolls = 0;
    if (!KickUsbBoostWatchdog ()) {
      StopUsbHost ();
    }
  }
}

VOID
EFIAPI
UsbPortPowerEnable (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Index;
  ROCKCHIP_I2C_MASTER_PROTOCOL  *Bus;
  UINT8                         Id[4];
  USB_TYPEC_ORIENTATION         Orientation;
  UINTN                         Elapsed;

  if ((mOrientation != UsbTypeCOrientationUnknown) &&
      (UsbTypeCGetOrientation (0) != UsbTypeCOrientationUnknown))
  {
    return;
  }

  // Already a host on the partner's VBUS: leave the port as it is.
  if ((mPoweredOrientation != UsbTypeCOrientationUnknown) &&
      (UsbTypeCGetOrientation (0) != UsbTypeCOrientationUnknown))
  {
    return;
  }

  mPoweredOrientation = UsbTypeCOrientationUnknown;

  Status = gBS->LocateHandleBuffer (ByProtocol, &gRockchipI2cMasterProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return;
  }

  for (Index = 0; Index < Count; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gRockchipI2cMasterProtocolGuid, (VOID **)&Bus);
    if (!EFI_ERROR (Status) && (Bus->Bus == VITA_POWER_I2C_BUS)) {
      Status = gBS->HandleProtocol (Handles[Index], &gEfiI2cMasterProtocolGuid, (VOID **)&mI2c);
      if (!EFI_ERROR (Status)) {
        break;
      }
    }
  }

  FreePool (Handles);
  if (mI2c != NULL) {
    // Sample the gauge before handing off to the OS. Keep its profile and
    // operating mode under the control of the existing battery firmware.
    if (ReadRegister (CW221X_ADDRESS, CW221X_CHIP_ID, Id, 1) &&
        (Id[0] == CW221X_EXPECTED_ID) &&
        ReadRegister (CW221X_ADDRESS, CW221X_VCELL, Id, sizeof (Id)))
    {
      DEBUG ((DEBUG_INFO, "Vita Pro battery: CW221x, %u mV, raw SOC %u%%\n",
        (((UINT32)Id[0] << 8) | Id[1]) * 5 / 16, (UINT32)Id[2]));
    } else {
      DEBUG ((DEBUG_INFO, "Vita Pro battery: CW221x did not return telemetry\n"));
    }
  }

  if ((mI2c == NULL) ||
      !ReadRegister (HUSB311_ADDRESS, HUSB311_ID, Id, sizeof (Id)) ||
      (Id[0] != 0x99) || (Id[1] != 0x2E) || (Id[2] != 0x11) || (Id[3] != 0x03))
  {
    DEBUG ((DEBUG_ERROR, "Vita Pro USB-C: HUSB311 did not identify on I2C6\n"));
    return;
  }

  if (!ReadRegister (SGM41542_ADDRESS, SGM41542_PART_ID, Id, 1) ||
      ((Id[0] & SGM41542_PART_MASK) != SGM41542_PART_VALUE))
  {
    DEBUG ((DEBUG_ERROR, "Vita Pro USB-C: SGM41542 did not identify on I2C6\n"));
    return;
  }

  // Cancel a previous OS's boost request on warm reboot. Leave the port
  // as a sink if VBUS is already driven by a charger or host.
  if (!WaitForTcpc () ||
      !StopUsbHost () ||
      !UpdateRegister (HUSB311_ADDRESS, HUSB311_POWER_MONITOR, 0, HUSB311_MONITOR_ON))
  {
    DEBUG ((DEBUG_ERROR, "Vita Pro USB-C: could not initialize VBUS detection\n"));
    return;
  }

  MicroSecondDelay (20000);
  if (!VbusIsUnpowered ()) {
    //
    // The partner supplies VBUS. Stay the power sink (Rd, boost off), and
    // if it is there to stay, let the USB controller run as a host on it.
    //
    mPoweredOrientation = ReadPoweredOrientation ();
    if (mPoweredOrientation != UsbTypeCOrientationUnknown) {
      UpdateRegister (
        HUSB311_ADDRESS,
        HUSB311_TCPC_CTRL,
        HUSB311_PLUG_REVERSE,
        (mPoweredOrientation == UsbTypeCOrientationReverse) ? HUSB311_PLUG_REVERSE : 0
        );
      DEBUG ((DEBUG_INFO, "Vita Pro USB-C: partner supplies VBUS, USB host on CC%u\n", mPoweredOrientation));
    } else {
      DEBUG ((DEBUG_INFO, "Vita Pro USB-C: VBUS active or unavailable, staying in sink mode\n"));
    }

    return;
  }

  if (!UpdateRegister (HUSB311_ADDRESS, HUSB311_POWER_CTRL, BIT0, 0) ||
      !WriteRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RP))
  {
    StopUsbHost ();
    return;
  }

  Orientation = WaitForSink ();
  if (Orientation == UsbTypeCOrientationUnknown) {
    DEBUG ((DEBUG_INFO, "Vita Pro USB-C: no stable sink detected\n"));
    StopUsbHost ();
    return;
  }

  // Ra on the other pin (a powered cable or adapter) can only be seen now,
  // with Rp still on both; DisplayPort Alt Mode turns VCONN on for it.
  mSinkOtherRa = mOtherCc == HUSB311_CC_RA;

  if (!UpdateRegister (HUSB311_ADDRESS, HUSB311_TCPC_CTRL, HUSB311_PLUG_REVERSE,
                       (Orientation == UsbTypeCOrientationReverse) ? HUSB311_PLUG_REVERSE : 0) ||
      !WriteRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL,
                      (Orientation == UsbTypeCOrientationNormal) ? HUSB311_ROLE_CC1 : HUSB311_ROLE_CC2))
  {
    DEBUG ((DEBUG_ERROR, "Vita Pro USB-C: could not select the active CC pin\n"));
    StopUsbHost ();
    return;
  }

  MicroSecondDelay (ATTACH_POLL_MS * 1000);
  if ((ReadOrientation () != Orientation) || !VbusIsUnpowered () ||
      !UpdateRegister (SGM41542_ADDRESS, SGM41542_VOLTAGE, SGM41542_BOOST_MASK, SGM41542_BOOST_5V) ||
      !UpdateRegister (SGM41542_ADDRESS, SGM41542_TIMER, SGM41542_WATCHDOG, SGM41542_WATCHDOG) ||
      !UpdateRegister (SGM41542_ADDRESS, SGM41542_POWER, 0, SGM41542_OTG_ENABLE | SGM41542_KICK))
  {
    DEBUG ((DEBUG_ERROR, "Vita Pro USB-C: sink changed or boost setup failed\n"));
    StopUsbHost ();
    return;
  }

  for (Elapsed = 0; Elapsed < BOOST_TIMEOUT_MS; Elapsed += ATTACH_POLL_MS) {
    MicroSecondDelay (ATTACH_POLL_MS * 1000);
    if (ReadOrientation () != Orientation) {
      break;
    }
    if (UsbBoostIsOn ()) {
      mOrientation = Orientation;
      break;
    }
  }

  if (mOrientation == UsbTypeCOrientationUnknown) {
    DEBUG ((DEBUG_ERROR, "Vita Pro USB-C: 5 V boost did not come up on CC%u\n", Orientation));
    StopUsbHost ();
    return;
  }

  if (mCableEvent == NULL) {
    Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, CheckUsbCable, NULL, &mCableEvent);
    if (!EFI_ERROR (Status)) {
      Status = gBS->SetTimer (mCableEvent, TimerPeriodic, 200 * 10000);
      if (EFI_ERROR (Status)) {
        gBS->CloseEvent (mCableEvent);
        mCableEvent = NULL;
      }
    }
  }

  if (mCableEvent == NULL) {
    StopUsbHost ();
  } else {
    DEBUG ((DEBUG_INFO, "Vita Pro USB-C: 5 V host power on CC%u\n", Orientation));
  }
}

// Whether the partner's VBUS is gone. Three looks: after one failed or odd
// reading the port would be taken away from the OS until a restart.
STATIC
BOOLEAN
PartnerVbusGone (
  IN BOOLEAN  AskCharger
  )
{
  UINTN  Look;
  UINT8  Value;

  for (Look = 0; Look < 3; Look++) {
    if (Look != 0) {
      MicroSecondDelay (10000);
    }

    if ((ReadRegister (HUSB311_ADDRESS, HUSB311_POWER_STATUS, &Value, 1) && ((Value & HUSB311_VBUS_PRESENT) != 0)) ||
        (AskCharger && ReadRegister (SGM41542_ADDRESS, SGM41542_INPUT_STATUS, &Value, 1) &&
         ((Value & SGM41542_VBUS_GOOD) != 0)))
    {
      return FALSE;
    }
  }

  return TRUE;
}

USB_TYPEC_ORIENTATION
EFIAPI
UsbTypeCGetOrientation (
  IN UINT32  Port
  )
{
  UINTN  Look;

  if (Port != 0) {
    return UsbTypeCOrientationUnknown;
  }

  if (mOrientation == UsbTypeCOrientationUnknown) {
    // Not supplying a device. A dock or monitor that supplies this end and
    // was put into DisplayPort mode (UsbTypeCDpAltModeEnter) still counts
    // as attached while its VBUS is there.
    if ((mDockOrientation != UsbTypeCOrientationUnknown) && PartnerVbusGone (FALSE)) {
      mDockOrientation = UsbTypeCOrientationUnknown;
    }

    if (mDockOrientation != UsbTypeCOrientationUnknown) {
      return mDockOrientation;
    }

    // A powered hub: the host role lasts as long as its VBUS does. The
    // charger's detector counts too; the TCPC comparator alone drops out
    // for a moment when a Power Delivery source renegotiates.
    if ((mPoweredOrientation != UsbTypeCOrientationUnknown) && PartnerVbusGone (TRUE)) {
      mPoweredOrientation = UsbTypeCOrientationUnknown;
    }

    return mPoweredOrientation;
  }

  // Refresh the hardware timeout for the OS handoff. Firmware timers stop
  // at ExitBootServices, so VBUS expires unless a port driver takes over.
  for (Look = 0; Look < 3; Look++) {
    if (Look != 0) {
      MicroSecondDelay (10000);
    }

    if ((ReadOrientation () == mOrientation) && UsbBoostIsOn () && KickUsbBoostWatchdog ()) {
      return mOrientation;
    }
  }

  StopUsbHost ();
  return mOrientation;
}

/*
 * A device waits for this end's Rp, a charger for its Rd: every fifth look
 * shows Rp on both lines, and the next one reads them and goes back to Rd.
 */
BOOLEAN
EFIAPI
UsbTypeCSinkArrived (
  IN BOOLEAN  Look
  )
{
  STATIC UINTN    Looks;
  STATIC BOOLEAN  ShowsRp;
  BOOLEAN         Found;

  if (ShowsRp) {
    Found   = Look && (ReadOrientation () != UsbTypeCOrientationUnknown);
    ShowsRp = FALSE;
    WriteRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RD);
    return Found;
  }

  if (Look && (mI2c != NULL) && (++Looks % 5 == 0) &&
      (mOrientation == UsbTypeCOrientationUnknown) && (mPoweredOrientation == UsbTypeCOrientationUnknown) &&
      VbusIsUnpowered ())
  {
    ShowsRp = WriteRegister (HUSB311_ADDRESS, HUSB311_ROLE_CTRL, HUSB311_ROLE_RP);
  }

  return FALSE;
}

/*
 * UsbTypeCDpAltModeEnter -- DisplayPort Alt Mode on the USB-C port.
 *
 * Two cases. This end supplies 5 V to an attached sink (an adapter or a
 * monitor that does not power the handheld): the boot-time attach above
 * already chose the CC pin, set the controller's orientation and turned
 * the boost converter on. Or the partner supplies VBUS (a dock or monitor
 * that charges the handheld): nothing was attached as far as this file
 * knows, and the runtime driver reads the plug's orientation off CC,
 * makes the sink's contract and takes the USB host data role first.
 *
 * The AUX channel reaches SBU1/SBU2 through AC coupling, with a DC bias
 * from two SoC pads: GPIO4_B6 (sbu1-dc-gpios) and GPIO4_B7 (sbu2-dc-gpios)
 * in rk3576-rg-vita-pro.dts. The vendor kernel's phy-rockchip-usbdp.c
 * drives them by orientation: normal sbu1 = 0, sbu2 = 1; flipped the other
 * way round.
 *
 * The Power Delivery side is BatteryRuntimeDxe's (UsbPdDpSrc.c): it owns
 * the controller after ExitBootServices and keeps answering the partner.
 */
EFI_STATUS
EFIAPI
UsbTypeCDpAltModeEnter (
  IN  UINT32              Port,
  OUT USB_TYPEC_DP_STATE  *State
  )
{
  VITA_USB_DP_PROTOCOL  *UsbDp;
  VITA_USB_DP_RESULT    Result;
  BOOLEAN               Flip;

  State->Active        = FALSE;
  State->Hpd           = FALSE;
  State->PinAssignment = '-';
  State->Orientation   = (Port == 0) ? mOrientation : UsbTypeCOrientationUnknown;
  mDockOrientation     = UsbTypeCOrientationUnknown;
  if (Port != 0) {
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&mUsbDpGuid, NULL, (VOID **)&UsbDp))) {
    DEBUG ((DEBUG_WARN, "Vita Pro USB-C DP: BatteryRuntimeDxe's protocol is missing\n"));
    return EFI_SUCCESS;
  }

  if (EFI_ERROR (UsbDp->Enter ((mOrientation != UsbTypeCOrientationUnknown) && mSinkOtherRa, &Result))) {
    DEBUG ((DEBUG_INFO, "Vita Pro USB-C DP: no partner to try, or no contract with it\n"));
    return EFI_SUCCESS;
  }

  if (Result.Orientation != 0) {
    // The partner supplies VBUS: the runtime driver read the orientation.
    if ((mOrientation != UsbTypeCOrientationUnknown) || !Result.Configured) {
      return EFI_SUCCESS;
    }

    mDockOrientation   = (Result.Orientation == 2) ? UsbTypeCOrientationReverse : UsbTypeCOrientationNormal;
    State->Orientation = mDockOrientation;
  } else if (mOrientation == UsbTypeCOrientationUnknown) {
    return EFI_SUCCESS;
  }

  Flip = State->Orientation == UsbTypeCOrientationReverse;
  GpioPinWrite (4, GPIO_PIN_PB6, Flip);
  GpioPinWrite (4, GPIO_PIN_PB7, !Flip);
  GpioPinSetDirection (4, GPIO_PIN_PB6, GPIO_PIN_OUTPUT);
  GpioPinSetDirection (4, GPIO_PIN_PB7, GPIO_PIN_OUTPUT);
  GpioPinSetFunction (4, GPIO_PIN_PB6, 0);
  GpioPinSetFunction (4, GPIO_PIN_PB7, 0);

  State->Active        = Result.Configured;
  State->Hpd           = Result.Hpd;
  State->PinAssignment = Result.PinName;
  DEBUG ((
    DEBUG_INFO,
    "Vita Pro USB-C DP: %a (step %u, %a), pin %c, HPD %u, SBU GPIO4_B6 %u GPIO4_B7 %u\n",
    Result.Configured ? "alt mode entered" : "not entered",
    Result.Step,
    (Result.Orientation != 0) ? "the partner supplies VBUS" : "5 V from here",
    Result.PinName,
    Result.Hpd,
    Flip,
    !Flip
    ));
  return EFI_SUCCESS;
}

VOID
EFIAPI
Usb2PhyResume (
  VOID
  )
{
  // The port uses USB2 PHY0. Follow the RK3576 USB2 PHY reset and tuning
  // sequence used by the other boards, leaving USB2 PHY1 alone.
  MmioWrite32 (CRU_CLKGATE_CON (47), 0xFFFF0000);
  MmioWrite32 (USB2PHY0_BASE + 0x10, 0x20000000);

  MmioWrite32 (CRU_SOFTRST_CON (28), 0x00010001);
  MicroSecondDelay (10);
  MmioWrite32 (CRU_SOFTRST_CON (28), 0x00010000);
  MicroSecondDelay (150);

  MmioWrite32 (USB2PHY0_BASE + 0x0C, 0x0F000900);
  MmioWrite32 (USB2PHY0_BASE + 0x10, 0x00180010);
  MmioWrite32 (USB2PHY0_BASE, 0x01FF0000);

  MmioWrite32 (CRU_SOFTRST_CON (28), 0x00010001);
  MicroSecondDelay (10);
  MmioWrite32 (CRU_SOFTRST_CON (28), 0x00010000);
  MicroSecondDelay (2000);
}
