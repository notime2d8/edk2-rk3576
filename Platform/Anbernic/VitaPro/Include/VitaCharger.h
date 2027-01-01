// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// The battery and charger for the charge screen (ChargeScreenDxe), at boot
// time only. BatteryRuntimeDxe owns I2C6 (gauge, charger, port controller),
// so it keeps the charger set up and runs the USB Power Delivery sink while
// the screen is up, the same way it does for Windows' vitausbc poller.

#ifndef VITA_CHARGER_H_
#define VITA_CHARGER_H_

#include "VitaBatteryTelemetry.h"

#define VITA_CHARGER_PROTOCOL_GUID \
  { 0x3c1b0f4e, 0x8d52, 0x4a7e, { 0x9b, 0x61, 0x2f, 0x47, 0xd0, 0x1c, 0x5e, 0x93 } }

#define VITA_CHARGER_REVISION  3

typedef struct {
  BOOLEAN    ExternalPower;   // a charger supplies VBUS, or is restarting after a Hard Reset
  UINT32     PdMillivolts;    // 0: no Power Delivery contract (5 V, Type-C current)
  UINT32     PdMilliamps;
} VITA_CHARGER_STATE;

// The gauge and the charger status, as Windows gets them.
typedef
EFI_STATUS
(EFIAPI *VITA_CHARGER_READ_BATTERY)(
  OUT VITA_BATTERY_TELEMETRY_V2  *Telemetry
  );

// Keep the charger set up and Power Delivery going. Call every few
// milliseconds: most calls only look at the port controller's ALERT line,
// and I2C is used every 250 ms or when ALERT says there is a message.
typedef
EFI_STATUS
(EFIAPI *VITA_CHARGER_SERVICE)(
  OUT VITA_CHARGER_STATE  *State
  );

// Leave the port as Windows' poller expects to find it: Power Delivery
// stopped (a contract in force gets one Hard Reset at the next attachment,
// which brings the source back to 5 V and makes it offer again).
typedef
VOID
(EFIAPI *VITA_CHARGER_STOP)(
  VOID
  );

// TRUE when this start follows a restart, a reset or a crash, not a
// shutdown: the note the last start left in the RTC is still there. Reading
// it takes it away; the answer is kept for the rest of this boot.
typedef
BOOLEAN
(EFIAPI *VITA_CHARGER_WAS_RUNNING)(
  VOID
  );

#define VITA_CHARGER_AT_CURRENT_LIMIT  0x20U   // the charger wants more than the limit gives
#define VITA_CHARGER_AT_VOLTAGE_LIMIT  0x40U   // the source sags: the charger takes less

// The input current limit, and whether it is what holds the charge back.
typedef
EFI_STATUS
(EFIAPI *VITA_CHARGER_READ_INPUT)(
  OUT UINT32  *LimitMilliamps,
  OUT UINT8   *AtLimit
  );

typedef struct {
  UINT32                       Revision;
  VITA_CHARGER_READ_BATTERY    ReadBattery;
  VITA_CHARGER_SERVICE         Service;
  VITA_CHARGER_STOP            Stop;
  VITA_CHARGER_WAS_RUNNING     WasRunning;   // revision 2
  VITA_CHARGER_READ_INPUT      ReadInput;    // revision 3
} VITA_CHARGER_PROTOCOL;

#endif
