// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Charging by battery temperature (December 8, 2026).  The bands are the
// vendor device tree's cm-jeita-temp-charge-table for this handheld
// (0-15 C 2.4 A, 15-45 C full, 45-60 C 4.2 V, nothing outside 0-60 C), with
// three changes: the cell's own 4.35 V where the table says 4.4 V; 2 A in
// the hot band, where the table's 6 A is more than the charger can give, so
// that the battery cools and can finish at full voltage; and a few degrees
// of hysteresis on the way back to a milder band.  On the 18 W charge logged
// that day the battery sat at 45-47.5 C from 72% to full with no limit.
//
// No dependency on anything but integers: built for the firmware and for
// the host test (tests/pd-host/test_temp.c).

#ifndef CHARGE_TEMP_H_
#define CHARGE_TEMP_H_

typedef enum {
  ChargeTempNormal = 0,   // 15 to 45 C: 3 A, 4.35 V
  ChargeTempCold,         // 0 to 15 C: 2.4 A, 4.35 V
  ChargeTempHot,          // 45 to 60 C: 2 A, 4.2 V
  ChargeTempFrozen,       // below 0 C: no charging
  ChargeTempTooHot,       // 60 C and above: no charging
  ChargeTempUnknown       // no reading since the start: 1 A, 4.35 V
} CHARGE_TEMP_BAND;

// Tenths of a degree Celsius, as the gauge telemetry has them.
#define CHARGE_TEMP_FROZEN     0
#define CHARGE_TEMP_COLD       150
#define CHARGE_TEMP_HOT        450
#define CHARGE_TEMP_TOO_HOT    600
#define CHARGE_TEMP_HYST       30     // back toward normal only this far past the edge
#define CHARGE_TEMP_HYST_HOT   20     // out of "no charging" a little sooner

// SGM41542 register values: ICHG is 60 mA a step, VREG 3.856 V + 32 mV a
// step (15 is 4.352 V).
#define CHARGE_TEMP_ICHG_3A    50
#define CHARGE_TEMP_ICHG_2A4   40
#define CHARGE_TEMP_ICHG_2A    33     // 1.98 A
#define CHARGE_TEMP_ICHG_1A    16     // 0.96 A
#define CHARGE_TEMP_VREG_4V35  15
#define CHARGE_TEMP_VREG_4V2   11     // 4.208 V

// The band a reading alone puts the battery in.
static inline CHARGE_TEMP_BAND
ChargeTempPlain (
  int  DeciCelsius
  )
{
  if (DeciCelsius < CHARGE_TEMP_FROZEN) {
    return ChargeTempFrozen;
  }

  if (DeciCelsius < CHARGE_TEMP_COLD) {
    return ChargeTempCold;
  }

  if (DeciCelsius < CHARGE_TEMP_HOT) {
    return ChargeTempNormal;
  }

  if (DeciCelsius < CHARGE_TEMP_TOO_HOT) {
    return ChargeTempHot;
  }

  return ChargeTempTooHot;
}

// How far from normal a band is, and on which side: -2 frozen .. 2 too hot.
static inline int
ChargeTempRank (
  CHARGE_TEMP_BAND  Band
  )
{
  switch (Band) {
    case ChargeTempFrozen: return -2;
    case ChargeTempCold:   return -1;
    case ChargeTempHot:    return 1;
    case ChargeTempTooHot: return 2;
    default:               return 0;
  }
}

// The next band, from the one in force and a new reading.  A move away
// from normal happens at the edge; a move back only once the reading is
// the hysteresis past it, so a battery sitting on an edge does not flip.
static inline CHARGE_TEMP_BAND
ChargeTempNext (
  CHARGE_TEMP_BAND  Now,
  int               DeciCelsius
  )
{
  CHARGE_TEMP_BAND  Plain;
  int               RankNow;
  int               RankPlain;

  Plain = ChargeTempPlain (DeciCelsius);
  if (Now == ChargeTempUnknown) {
    return Plain;
  }

  RankNow   = ChargeTempRank (Now);
  RankPlain = ChargeTempRank (Plain);
  if (RankPlain == RankNow) {
    return Now;
  }

  // Further from normal on the same side, or across to the other side.
  if (((RankNow >= 0) && (RankPlain > RankNow)) || ((RankNow <= 0) && (RankPlain < RankNow)) ||
      ((RankNow > 0) && (RankPlain < 0)) || ((RankNow < 0) && (RankPlain > 0)))
  {
    return Plain;
  }

  // Milder: only with the margin, and then to wherever that margin puts it.
  switch (Now) {
    case ChargeTempTooHot:
      return (DeciCelsius <= CHARGE_TEMP_TOO_HOT - CHARGE_TEMP_HYST_HOT)
             ? ChargeTempNext (ChargeTempHot, DeciCelsius) : Now;
    case ChargeTempHot:
      return (DeciCelsius <= CHARGE_TEMP_HOT - CHARGE_TEMP_HYST) ? Plain : Now;
    case ChargeTempFrozen:
      return (DeciCelsius >= CHARGE_TEMP_FROZEN + CHARGE_TEMP_HYST_HOT)
             ? ChargeTempNext (ChargeTempCold, DeciCelsius) : Now;
    case ChargeTempCold:
      return (DeciCelsius >= CHARGE_TEMP_COLD + CHARGE_TEMP_HYST) ? Plain : Now;
    default:
      return Plain;
  }
}

// The band for this pass.  With no reading since the start the battery may
// be hot or cold: it charges slowly (user, December 28, 2026).  When the readings stop, the last band stays, a stop for heat or cold
// included: charging comes back only with a reading that allows it.
static inline CHARGE_TEMP_BAND
ChargeTempPass (
  CHARGE_TEMP_BAND  Now,
  int               Seen,
  int               Fresh,
  int               DeciCelsius
  )
{
  if (!Seen) {
    return ChargeTempUnknown;
  }

  return Fresh ? ChargeTempNext (Now, DeciCelsius) : Now;
}

static inline int
ChargeTempAllows (
  CHARGE_TEMP_BAND  Band
  )
{
  return (Band != ChargeTempFrozen) && (Band != ChargeTempTooHot);
}

// The ICHG and VREG register fields for a band.  The two "no charging"
// bands keep the gentlest of their side, for the moment charging returns.
static inline unsigned
ChargeTempIchg (
  CHARGE_TEMP_BAND  Band
  )
{
  switch (Band) {
    case ChargeTempFrozen:
    case ChargeTempCold:   return CHARGE_TEMP_ICHG_2A4;
    case ChargeTempHot:
    case ChargeTempTooHot: return CHARGE_TEMP_ICHG_2A;
    case ChargeTempUnknown: return CHARGE_TEMP_ICHG_1A;
    default:               return CHARGE_TEMP_ICHG_3A;
  }
}

static inline unsigned
ChargeTempVreg (
  CHARGE_TEMP_BAND  Band
  )
{
  return ((Band == ChargeTempHot) || (Band == ChargeTempTooHot)) ? CHARGE_TEMP_VREG_4V2 : CHARGE_TEMP_VREG_4V35;
}

#endif
