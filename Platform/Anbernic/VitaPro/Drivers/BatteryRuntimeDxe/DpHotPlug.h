// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// DisplayPort on the USB-C port for a screen plugged in, flipped over or
// swapped after the OS started (December 8, 2026): the register values and
// decisions of BatteryRuntimeDxe's hot-plug path, as plain integers so that
// the host test (tests/pd-host/test_dphot.c) checks them.
//
// At boot UsbHcd's ExitBootServices handler does the PHY side once, for the
// plug that is there then (UsbHcd.c Rk3576UsbDpPhyUsb3Init with DP lanes,
// Rk3576UsbDpDpEnable), and the board library sets the SBU bias
// (UsbTypeC.c UsbTypeCDpAltModeEnter). Under the OS (unless the
// VitaProUsbcDpHotPlug variable is 0), BatteryRuntimeDxe does the same for
// every new attachment that takes DisplayPort mode:
//
//   1. the PHY brought up again for the plug's side with the DisplayPort
//      half's init reset released, only when it is not already that way
//      (mainline rk_udphy_power_on: a mode or orientation change means
//      rk_udphy_init again, with the U3 port disabled around it);
//   2. PD_VO1 and the DP controller's clocks on, two DP lanes enabled on
//      the DP pads, which DP lane drives each pad and the AUX polarity in
//      VO1_GRF_SOC_CON0, the SBU bias GPIOs;
//   3. HPD, forced from software as at boot, high.
//
// At a detach HPD goes low. The display driver (wddm-mali-g52 dp.c) reads
// VitaProUsbCDpState once a second, and starts over with the new lanes when
// its Generation moves.
//
// No dependency on anything but integers.

#ifndef DP_HOT_PLUG_H_
#define DP_HOT_PLUG_H_

// USBDP PHY PMA CMN_LANE_MUX_AND_EN (0x288): bits 7:4 pad n muxed to DP,
// 3:0 DP lane enables (Rk3576UsbDpPhyLib.c, UsbHcd.c Rk3576UsbDpDpEnable).
#define DP_HOT_MUX_NORMAL     0xC0U     // pads 2, 3 to DP; USB on 0, 1
#define DP_HOT_MUX_FLIPPED    0x30U     // pads 0, 1 to DP; USB on 2, 3
#define DP_HOT_MUX_MASK       0xF0U
#define DP_HOT_EN_NORMAL      0x0CU
#define DP_HOT_EN_FLIPPED     0x03U
#define DP_HOT_EN_MASK        0x0FU

// VO1_GRF_SOC_CON0: [7:0] two bits a pad, the DP lane driving it; bits 8/9
// AUX output and input inverted; bit 10 HPD from software, bit 11 its
// level (mainline rk3576 udphy cfg dp_lane_reg / hpd_trigger, UsbHcd.c).
#define DP_HOT_GRF_LANES_MASK 0x03FFU
#define DP_HOT_GRF_HPD_SEL    0x0400U
#define DP_HOT_GRF_HPD_HIGH   0x0800U
// Normal: lane 0 on pad 2, lane 1 on pad 3. Flipped: lane 0 on pad 0,
// lane 1 on pad 1, AUX inverted. Exactly what UsbHcd.c writes at boot.
#define DP_HOT_GRF_NORMAL     ((0U << 4) | (1U << 6))
#define DP_HOT_GRF_FLIPPED    ((0U << 0) | (1U << 2) | 0x0100U | 0x0200U)

// CMN_DP_RSTN (0x38C) bit 3, and the LCPLL done bits (0x350).
#define DP_HOT_DP_INIT_RSTN   0x08U
#define DP_HOT_LCPLL_DONE     0xC0U     // AFC done | lock done

// Rockchip write-masked register value: Mask in the high half.
#define DP_HOT_HIWORD(Mask, Value)  ((((UINT32)(Mask)) << 16) | (UINT32)(Value))

static inline UINT32
DpHotMux (
  IN BOOLEAN  Flip
  )
{
  return Flip ? DP_HOT_MUX_FLIPPED : DP_HOT_MUX_NORMAL;
}

static inline UINT32
DpHotLaneEnables (
  IN BOOLEAN  Flip
  )
{
  return Flip ? DP_HOT_EN_FLIPPED : DP_HOT_EN_NORMAL;
}

static inline UINT32
DpHotGrfLanes (
  IN BOOLEAN  Flip
  )
{
  return Flip ? DP_HOT_GRF_FLIPPED : DP_HOT_GRF_NORMAL;
}

// Which way up the PHY's lanes are now: 1 normal (CC1), 2 flipped (CC2),
// 0 neither (a PHY never brought up, or in reset).
static inline UINT8
DpHotPhySide (
  IN UINT32  LaneMux
  )
{
  if ((LaneMux & DP_HOT_MUX_MASK) == DP_HOT_MUX_NORMAL) {
    return 1;
  }

  if ((LaneMux & DP_HOT_MUX_MASK) == DP_HOT_MUX_FLIPPED) {
    return 2;
  }

  return 0;
}

// The PHY is up for this side with its DisplayPort half out of init reset:
// nothing needs resetting before the lanes are given to DP.
static inline BOOLEAN
DpHotPhyReady (
  IN UINT32   LaneMux,
  IN UINT32   DpRstn,
  IN UINT32   LcpllDone,
  IN BOOLEAN  Flip
  )
{
  return ((LcpllDone & DP_HOT_LCPLL_DONE) == DP_HOT_LCPLL_DONE) &&
         ((DpRstn & DP_HOT_DP_INIT_RSTN) != 0) &&
         (DpHotPhySide (LaneMux) == (Flip ? 2 : 1));
}

//
// What to do with an attachment in DisplayPort mode whose lanes are not
// set yet, once per poll.
//
// Resetting the PHY under the display driver is the one dangerous step: it
// reads and writes the PHY's DP half while it trains a link, and the PMA's
// registers are held in reset for 10 ms of the bring-up. So the PHY is only
// brought up again when HPD has been low long enough for the driver to have
// seen it (it looks once a second, then parks the link) and the DP
// controller no longer transmits. Otherwise wait, at most DP_HOT_WAIT_MS
// from the mode's entry: a driver that keeps the link running is left
// alone, and the screen stays dark (traced).
//
#define DP_HOT_QUIET_MS  1500U
#define DP_HOT_WAIT_MS   8000U

typedef enum {
  DpHotLanes = 1,     // the PHY is ready for this side: lanes, HPD high
  DpHotRebuild,       // bring the PHY up for this side first
  DpHotWait,          // ask again at the next poll
  DpHotGiveUp         // waited too long: leave the screen dark
} DP_HOT_ACTION;

// HPD is low and has been long enough, and the link is not running: the
// PHY may be reset.
static inline BOOLEAN
DpHotQuiet (
  IN BOOLEAN  Ready,         // HPD is forced high now
  IN UINT64   NowMs,
  IN UINT64   HpdLowMs,      // HPD went low; 0: it never was high under the OS
  IN BOOLEAN  Transmitting   // the DP controller drives its lanes
  )
{
  return !Ready && ((HpdLowMs == 0) || (NowMs - HpdLowMs >= DP_HOT_QUIET_MS)) && !Transmitting;
}

static inline DP_HOT_ACTION
DpHotNext (
  IN BOOLEAN  PhyReady,
  IN UINT64   NowMs,
  IN UINT64   EnteredMs,     // the mode was configured
  IN UINT64   HpdLowMs,
  IN BOOLEAN  Transmitting
  )
{
  if (PhyReady) {
    return DpHotLanes;
  }

  if (DpHotQuiet (FALSE, NowMs, HpdLowMs, Transmitting)) {
    return DpHotRebuild;
  }

  return (NowMs - EnteredMs >= DP_HOT_WAIT_MS) ? DpHotGiveUp : DpHotWait;
}

#endif
