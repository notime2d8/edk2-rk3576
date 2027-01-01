// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// What the charge screen measured: a line a minute, kept in memory and
// stored once, when the screen is left, in the variable ChargeScreenLog
// (scripts/charge-log.py shows it). When it is full, two lines become one and
// the time between lines doubles, so any night fits.

#ifndef CHARGE_LOG_H_
#define CHARGE_LOG_H_

#define CHARGE_LOG_NAME       L"ChargeScreenLog"
#define CHARGE_LOG_SIGNATURE  SIGNATURE_32 ('C', 'S', 'L', '1')
#define CHARGE_LOG_LINES      120       // even
#define CHARGE_LOG_SECONDS    60

// CHARGE_LOG_LINE.Flags: VITA_BATTERY_* and VITA_CHARGER_AT_* as they are.
#define CHARGE_LOG_LIT        0x08U

#pragma pack (1)
typedef struct {
  UINT16    Charge;           // 0.01 %
  UINT16    Millivolts;       // battery
  INT16     Milliamps;        // into the battery, the mean since the last line
  INT16     DeciCelsius;      // battery
  UINT16    InputMilliamps;   // the charger's input limit
  UINT16    InputMillivolts;  // the Power Delivery contract, 0: plain 5 V
  UINT8     Flags;
  UINT8     Savings;          // CHARGE_SAVE_* in force since the last line
} CHARGE_LOG_LINE;

typedef struct {
  UINT32             Signature;
  UINT16             Seconds;       // between two lines
  UINT16             Count;
  UINT8              Wanted;        // CHARGE_SAVE_*
  UINT8              Failed;        // CHARGE_SAVE_* that could not be taken back
  UINT16             Reserved;
  CHARGE_LOG_LINE    Line[CHARGE_LOG_LINES];
} CHARGE_LOG;
#pragma pack ()

STATIC
VOID
ChargeLogAdd (
  IN OUT CHARGE_LOG             *Log,
  IN     CONST CHARGE_LOG_LINE  *Line
  )
{
  UINTN  Index;
  INT32  Sum;

  Log->Line[Log->Count++] = *Line;
  if (Log->Count < CHARGE_LOG_LINES) {
    return;
  }

  for (Index = 0; Index < CHARGE_LOG_LINES / 2; Index++) {
    Sum                         = Log->Line[2 * Index].Milliamps + Log->Line[2 * Index + 1].Milliamps;
    Log->Line[Index]            = Log->Line[2 * Index + 1];
    Log->Line[Index].Milliamps  = (INT16)(Sum / 2);
  }

  Log->Count    = CHARGE_LOG_LINES / 2;
  Log->Seconds *= 2;
}

#endif
