// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for ChargeTemp.h: the charging bands by battery temperature.
#include <stdio.h>
#include "../../ChargeTemp.h"

static int Checks, Fails;
#define CHECK(c, n) do { Checks++; if (!(c)) { Fails++; printf ("FAIL %s\n", n); } } while (0)

int
main (
  void
  )
{
  CHARGE_TEMP_BAND  B;
  int               T;
  int               Flips;

  CHECK (ChargeTempPlain (-5) == ChargeTempFrozen, "below 0 C is frozen");
  CHECK (ChargeTempPlain (0) == ChargeTempCold, "0 C is cold");
  CHECK (ChargeTempPlain (149) == ChargeTempCold, "14.9 C is cold");
  CHECK (ChargeTempPlain (150) == ChargeTempNormal, "15 C is normal");
  CHECK (ChargeTempPlain (445) == ChargeTempNormal, "44.5 C is normal");
  CHECK (ChargeTempPlain (450) == ChargeTempHot, "45 C is hot");
  CHECK (ChargeTempPlain (595) == ChargeTempHot, "59.5 C is hot");
  CHECK (ChargeTempPlain (600) == ChargeTempTooHot, "60 C is too hot");

  // Warming up through the December 8 charge: 38 C to 47.5 C and back.
  B = ChargeTempNormal;
  B = ChargeTempNext (B, 380);  CHECK (B == ChargeTempNormal, "38 C stays normal");
  B = ChargeTempNext (B, 445);  CHECK (B == ChargeTempNormal, "44.5 C stays normal");
  B = ChargeTempNext (B, 450);  CHECK (B == ChargeTempHot, "45 C goes hot");
  B = ChargeTempNext (B, 475);  CHECK (B == ChargeTempHot, "47.5 C stays hot");
  B = ChargeTempNext (B, 445);  CHECK (B == ChargeTempHot, "44.5 C: still hot (hysteresis)");
  B = ChargeTempNext (B, 425);  CHECK (B == ChargeTempHot, "42.5 C: still hot");
  B = ChargeTempNext (B, 420);  CHECK (B == ChargeTempNormal, "42 C: back to normal");
  B = ChargeTempNext (B, 445);  CHECK (B == ChargeTempNormal, "44.5 C again: normal");

  // Hotter still.
  B = ChargeTempNext (ChargeTempHot, 600);     CHECK (B == ChargeTempTooHot, "60 C stops charging");
  B = ChargeTempNext (B, 585);                 CHECK (B == ChargeTempTooHot, "58.5 C: still stopped");
  B = ChargeTempNext (B, 580);                 CHECK (B == ChargeTempHot, "58 C: charging again, hot band");
  B = ChargeTempNext (ChargeTempNormal, 650);  CHECK (B == ChargeTempTooHot, "normal straight to too hot");
  B = ChargeTempNext (ChargeTempTooHot, 300);  CHECK (B == ChargeTempNormal, "too hot straight to normal at 30 C");
  B = ChargeTempNext (ChargeTempTooHot, 440);  CHECK (B == ChargeTempHot, "too hot to hot at 44 C, not normal");

  // The cold side.
  B = ChargeTempNext (ChargeTempNormal, 149);  CHECK (B == ChargeTempCold, "14.9 C goes cold");
  B = ChargeTempNext (B, 175);                 CHECK (B == ChargeTempCold, "17.5 C: still cold");
  B = ChargeTempNext (B, 180);                 CHECK (B == ChargeTempNormal, "18 C: normal");
  B = ChargeTempNext (ChargeTempCold, -5);     CHECK (B == ChargeTempFrozen, "below 0 C stops charging");
  B = ChargeTempNext (B, 15);                  CHECK (B == ChargeTempFrozen, "1.5 C: still stopped");
  B = ChargeTempNext (B, 20);                  CHECK (B == ChargeTempCold, "2 C: charging again, cold band");
  B = ChargeTempNext (ChargeTempFrozen, 250);  CHECK (B == ChargeTempNormal, "frozen straight to normal at 25 C");
  B = ChargeTempNext (ChargeTempFrozen, 160);  CHECK (B == ChargeTempCold, "frozen to cold at 16 C, not normal");
  B = ChargeTempNext (ChargeTempFrozen, 500);  CHECK (B == ChargeTempHot, "frozen to hot (a wild reading) follows it");
  B = ChargeTempNext (ChargeTempHot, 50);      CHECK (B == ChargeTempCold, "hot to cold follows the reading");

  // Readings that stop: the last band stays, a stop included, until one returns.
  for (T = 0; T < 100; T++) {
    for (int From = ChargeTempNormal; From <= ChargeTempTooHot; From++) {
      CHECK (ChargeTempPass ((CHARGE_TEMP_BAND)From, 1, 0, 250) == (CHARGE_TEMP_BAND)From, "no reading: the band stays");
    }
  }
  B = ChargeTempPass (ChargeTempHot, 1, 1, 610);  CHECK (!ChargeTempAllows (B), "61 C stops charging");
  B = ChargeTempPass (B, 1, 0, 610);              CHECK (!ChargeTempAllows (B), "readings gone: still stopped");
  B = ChargeTempPass (B, 1, 1, 590);              CHECK (!ChargeTempAllows (B), "back at 59 C: still stopped");
  B = ChargeTempPass (B, 1, 1, 580);              CHECK (B == ChargeTempHot, "back at 58 C: charging, hot band");
  B = ChargeTempPass (ChargeTempFrozen, 1, 0, -10);  CHECK (!ChargeTempAllows (B), "frozen, readings gone: still stopped");
  B = ChargeTempPass (B, 1, 1, 20);               CHECK (B == ChargeTempCold, "back at 2 C: charging, cold band");
  CHECK (ChargeTempPass (ChargeTempUnknown, 0, 0, 0) == ChargeTempUnknown, "never a reading: unknown");
  CHECK (ChargeTempAllows (ChargeTempUnknown), "never a reading: it charges");
  CHECK (ChargeTempPass (ChargeTempUnknown, 1, 1, 250) == ChargeTempNormal, "first reading 25 C: normal");
  CHECK (ChargeTempPass (ChargeTempUnknown, 1, 1, 440) == ChargeTempNormal, "first reading 44 C: normal");
  CHECK (ChargeTempPass (ChargeTempUnknown, 1, 1, 100) == ChargeTempCold, "first reading 10 C: cold");
  CHECK (ChargeTempPass (ChargeTempUnknown, 1, 1, 610) == ChargeTempTooHot, "first reading 61 C: stopped");

  // A reading that sits on an edge and wobbles half a degree does not flip.
  B = ChargeTempNormal;  Flips = 0;
  for (T = 0; T < 200; T++) {
    CHARGE_TEMP_BAND  N = ChargeTempNext (B, (T & 1) ? 450 : 445);
    if (N != B) { Flips++; }
    B = N;
  }
  CHECK (Flips == 1, "wobble at 45 C: one change only");

  // Every reading from -40 to 87.5 C, from every band: a result that
  // allows charging only inside 0-60 C, and the same again when repeated.
  for (T = -400; T <= 875; T += 5) {
    for (int From = ChargeTempNormal; From <= ChargeTempTooHot; From++) {
      CHARGE_TEMP_BAND  N = ChargeTempNext ((CHARGE_TEMP_BAND)From, T);
      CHECK (ChargeTempNext (N, T) == N, "settles in one step");
      if ((T < 0) || (T >= 600)) {
        CHECK (!ChargeTempAllows (N), "no charging outside 0-60 C");
      }
      if ((T >= 450) && ChargeTempAllows (N)) {
        CHECK (ChargeTempVreg (N) == CHARGE_TEMP_VREG_4V2, "4.2 V at 45 C and above");
      }
      if ((T < 150) && ChargeTempAllows (N)) {
        CHECK (ChargeTempIchg (N) == CHARGE_TEMP_ICHG_2A4, "2.4 A below 15 C");
      }
    }
  }

  CHECK (ChargeTempIchg (ChargeTempNormal) == 50 && ChargeTempVreg (ChargeTempNormal) == 15, "normal: 3 A, 4.35 V");
  CHECK (ChargeTempIchg (ChargeTempUnknown) == 16 && ChargeTempVreg (ChargeTempUnknown) == 15, "unknown: 1 A, 4.35 V");
  CHECK (ChargeTempIchg (ChargeTempHot) == 33 && ChargeTempVreg (ChargeTempHot) == 11, "hot: 2 A, 4.2 V");
  CHECK (ChargeTempIchg (ChargeTempCold) == 40 && ChargeTempVreg (ChargeTempCold) == 15, "cold: 2.4 A, 4.35 V");

  printf ("temp-test: %d checks, %d failed\n", Checks, Fails);
  return Fails != 0;
}
