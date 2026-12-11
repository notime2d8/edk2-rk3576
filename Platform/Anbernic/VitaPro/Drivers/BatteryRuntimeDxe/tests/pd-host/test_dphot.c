// SPDX-License-Identifier: BSD-2-Clause-Patent
// Host test for DpHotPlug.h: the DisplayPort hot-plug register values and
// when the PHY may be reset. `make dphot-test && ./dphot-test`.
#include <stdio.h>
#include "Base.h"
#include "../../DpHotPlug.h"

static int Checks, Fails;
#define CHECK(c, n) do { Checks++; if (!(c)) { Fails++; printf ("FAIL %s\n", n); } } while (0)

// The display driver's reading of what the firmware set (wddm-mali-g52
// dp_calc.h MwDpLanePads): a pad carries DP lane k when it is muxed to DP
// and enabled, and VO1_GRF_SOC_CON0 names lane k for it.
static unsigned
LanePads (
  UINT32  MuxEn,
  UINT32  Grf,
  UINT8   Pad[2]
  )
{
  unsigned  n = 0;

  Pad[0] = Pad[1] = 0xFF;
  for (unsigned pad = 0; pad < 4; pad++) {
    UINT32  lane;

    if (!(MuxEn & (1u << pad)) || !(MuxEn & (1u << (pad + 4)))) {
      continue;
    }

    lane = (Grf >> (2 * pad)) & 3;
    if ((lane < 2) && (Pad[lane] == 0xFF)) {
      Pad[lane] = (UINT8)pad;
      n++;
    }
  }

  return n;
}

int
main (
  void
  )
{
  UINT8  Pad[2];

  // The values UsbHcd.c Rk3576UsbDpDpEnable writes at boot.
  CHECK (DpHotLaneEnables (FALSE) == 0x0C && DpHotLaneEnables (TRUE) == 0x03, "lane enables as UsbHcd");
  CHECK (DpHotGrfLanes (FALSE) == ((0U << 4) | (1U << 6)), "normal GRF lanes as UsbHcd");
  CHECK (DpHotGrfLanes (TRUE) == ((0U << 0) | (1U << 2) | (1U << 8) | (1U << 9)), "flipped GRF lanes as UsbHcd");
  // The PHY library's lane mux (Rk3576UsbDpPhyLib.c step 3).
  CHECK (DpHotMux (FALSE) == ((1U << 6) | (1U << 7)) && DpHotMux (TRUE) == ((1U << 4) | (1U << 5)), "lane mux");

  // What the display driver finds: normal pads 2 and 3, flipped 0 and 1
  // (mainline rk_udphy_set_typec_default_mapping, pin D).
  CHECK (LanePads (DpHotMux (FALSE) | DpHotLaneEnables (FALSE), DpHotGrfLanes (FALSE), Pad) == 2 &&
         Pad[0] == 2 && Pad[1] == 3, "normal: DP lanes 0, 1 on pads 2, 3");
  CHECK (LanePads (DpHotMux (TRUE) | DpHotLaneEnables (TRUE), DpHotGrfLanes (TRUE), Pad) == 2 &&
         Pad[0] == 0 && Pad[1] == 1, "flipped: DP lanes 0, 1 on pads 0, 1");
  // The lanes of one side with the GRF of the other: no lane found.
  CHECK (LanePads (DpHotMux (TRUE) | DpHotLaneEnables (TRUE), DpHotGrfLanes (FALSE), Pad) != 2,
         "a flipped PHY with normal GRF lanes is not taken");
  // A PHY brought up for USB only (lane enables 0): nothing.
  CHECK (LanePads (DpHotMux (FALSE), DpHotGrfLanes (FALSE), Pad) == 0, "no lanes before DP is on");
  // HPD bits stay clear of the lane bits.
  CHECK ((DP_HOT_GRF_LANES_MASK & (DP_HOT_GRF_HPD_SEL | DP_HOT_GRF_HPD_HIGH)) == 0, "HPD bits apart");
  CHECK (DP_HOT_HIWORD (0x03FF, DpHotGrfLanes (TRUE)) == 0x03FF0304U, "write-masked GRF value");

  // Which side the PHY is on.
  CHECK (DpHotPhySide (0xC0) == 1 && DpHotPhySide (0xCC) == 1, "normal side");
  CHECK (DpHotPhySide (0x30) == 2 && DpHotPhySide (0x33) == 2, "flipped side");
  CHECK (DpHotPhySide (0x00) == 0 && DpHotPhySide (0xF0) == 0, "no side");

  // Ready: locked, DP half out of init reset, this side.
  CHECK (DpHotPhyReady (0xCC, 0x0C, 0xDE, FALSE), "boot DP, normal, ready");
  CHECK (!DpHotPhyReady (0xCC, 0x0C, 0xDE, TRUE), "boot DP normal, plug flipped: not ready");
  CHECK (!DpHotPhyReady (0xC0, 0x04, 0xDE, FALSE), "USB only (DP init reset held): not ready");
  CHECK (!DpHotPhyReady (0xC0, 0x0C, 0x3E, FALSE), "no lock: not ready");
  CHECK (DpHotPhyReady (0x30, 0x08, 0xC0, TRUE), "flipped, ready");

  // When the PHY may be reset.
  CHECK (DpHotQuiet (FALSE, 500, 0, FALSE), "HPD never high under the OS: quiet");
  CHECK (!DpHotQuiet (TRUE, 500000, 0, FALSE), "HPD high: never quiet");
  CHECK (!DpHotQuiet (FALSE, 10000, 9000, FALSE), "HPD low 1 s ago: not yet");
  CHECK (DpHotQuiet (FALSE, 10500, 9000, FALSE), "HPD low 1.5 s ago: quiet");
  CHECK (!DpHotQuiet (FALSE, 20000, 9000, TRUE), "link still transmitting: not quiet");

  // The decision per poll.
  CHECK (DpHotNext (TRUE, 1000, 900, 950, TRUE) == DpHotLanes, "ready PHY: lanes at once, even transmitting");
  CHECK (DpHotNext (FALSE, 1000, 900, 0, FALSE) == DpHotRebuild, "nothing at boot: rebuild");
  CHECK (DpHotNext (FALSE, 10000, 9900, 9000, FALSE) == DpHotWait, "replug 1 s after the unplug: wait");
  CHECK (DpHotNext (FALSE, 10600, 9900, 9000, FALSE) == DpHotRebuild, "then rebuild");
  CHECK (DpHotNext (FALSE, 15000, 9900, 9000, TRUE) == DpHotWait, "driver still transmitting: wait");
  CHECK (DpHotNext (FALSE, 17900, 9900, 9000, TRUE) == DpHotGiveUp, "8 s of it: give up");
  CHECK (DpHotNext (FALSE, 17899, 9900, 9000, TRUE) == DpHotWait, "just under 8 s: still waiting");

  printf ("dphot-test: %d checks, %d failed\n", Checks, Fails);
  return Fails != 0;
}
