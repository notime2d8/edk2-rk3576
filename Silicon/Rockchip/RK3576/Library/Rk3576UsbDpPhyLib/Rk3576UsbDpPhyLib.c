/** @file

  The USB3 half of the RK3576 USB/DP combo PHY. See Rk3576UsbDpPhyLib.h.

  The sequence and tables are phy-rockchip-usbdp.c's (rk_udphy_init,
  udphy_init_sequence, udphy_24m_refclk_cfg); addresses and bits are from
  rk3576.dtsi, clk-rk3576.c and rst-rk3576.c.

  Runs under the OS too: no DEBUG, no boot services, no globals that hold
  an address.

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include <Base.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/Rk3576UsbDpPhyLib.h>

#define HIWORD(Mask, Val)  (((UINT32)(Mask) << 16) | (Val))

#define CRU_GATE_CON0      0x800
#define CRU_SOFTRST_CON00  0xA00
#define CRU_SOFTRST_CON01  0xA04
#define PMU0_GRF_OSC_CON6  0x18
#define UDPHY_GRF_CON1     0x04

STATIC CONST RK3576_USBDP_PHY_BASES  mPhysical = {
  RK3576_PMU1CRU_BASE,
  RK3576_PMU0_GRF_BASE,
  RK3576_USBDPPHY_GRF_BASE,
  RK3576_UDPHY_PMA
};

STATIC CONST UINT16  mUdphyInitSequence[][2] = {
  { 0x0104, 0x44 }, { 0x0234, 0xe8 }, { 0x0248, 0x44 }, { 0x028c, 0x18 },
  { 0x081c, 0xe5 }, { 0x0878, 0x00 }, { 0x0994, 0x1c }, { 0x0af0, 0x00 },
  { 0x181c, 0xe5 }, { 0x1878, 0x00 }, { 0x1994, 0x1c }, { 0x1af0, 0x00 },
  { 0x0428, 0x60 }, { 0x0d58, 0x33 }, { 0x1d58, 0x33 }, { 0x0990, 0x74 },
  { 0x0d64, 0x17 }, { 0x08c8, 0x13 }, { 0x1990, 0x74 }, { 0x1d64, 0x17 },
  { 0x18c8, 0x13 }, { 0x0d90, 0x40 }, { 0x0da8, 0x40 }, { 0x0dc0, 0x40 },
  { 0x0dd8, 0x40 }, { 0x1d90, 0x40 }, { 0x1da8, 0x40 }, { 0x1dc0, 0x40 },
  { 0x1dd8, 0x40 }, { 0x03c0, 0x30 }, { 0x03c4, 0x06 }, { 0x0e10, 0x00 },
  { 0x1e10, 0x00 }, { 0x043c, 0x0f }, { 0x0d2c, 0xff }, { 0x1d2c, 0xff },
  { 0x0d34, 0x0f }, { 0x1d34, 0x0f }, { 0x08fc, 0x2a }, { 0x0914, 0x28 },
  { 0x0a30, 0x03 }, { 0x0e38, 0x03 }, { 0x0ecc, 0x27 }, { 0x0ed0, 0x22 },
  { 0x0ed4, 0x26 }, { 0x18fc, 0x2a }, { 0x1914, 0x28 }, { 0x1a30, 0x03 },
  { 0x1e38, 0x03 }, { 0x1ecc, 0x27 }, { 0x1ed0, 0x22 }, { 0x1ed4, 0x26 },
  { 0x0048, 0x0f }, { 0x0060, 0x3c }, { 0x0064, 0xf7 }, { 0x006c, 0x20 },
  { 0x0070, 0x7d }, { 0x0074, 0x68 }, { 0x0af4, 0x1a }, { 0x1af4, 0x1a },
  { 0x0440, 0x3f }, { 0x10d4, 0x08 }, { 0x20d4, 0x08 }, { 0x00d4, 0x30 },
  { 0x0024, 0x6e },
};

STATIC CONST UINT16  mUdphy24mRefclkCfg[][2] = {
  { 0x0090, 0x68 }, { 0x0094, 0x68 }, { 0x0128, 0x24 }, { 0x012c, 0x44 },
  { 0x0130, 0x3f }, { 0x0134, 0x44 }, { 0x015c, 0xa9 }, { 0x0160, 0x71 },
  { 0x0164, 0x71 }, { 0x0168, 0xa9 }, { 0x0174, 0xa9 }, { 0x0178, 0x71 },
  { 0x017c, 0x71 }, { 0x0180, 0xa9 }, { 0x018c, 0x41 }, { 0x0190, 0x00 },
  { 0x0194, 0x05 }, { 0x01ac, 0x2a }, { 0x01b0, 0x17 }, { 0x01b4, 0x17 },
  { 0x01b8, 0x2a }, { 0x01c8, 0x04 }, { 0x01cc, 0x08 }, { 0x01d0, 0x08 },
  { 0x01d4, 0x04 }, { 0x01d8, 0x20 }, { 0x01dc, 0x01 }, { 0x01e0, 0x09 },
  { 0x01e4, 0x03 }, { 0x01f0, 0x29 }, { 0x01f4, 0x02 }, { 0x01f8, 0x02 },
  { 0x01fc, 0x29 }, { 0x0208, 0x2a }, { 0x020c, 0x17 }, { 0x0210, 0x17 },
  { 0x0214, 0x2a }, { 0x0224, 0x20 }, { 0x03f0, 0x0a }, { 0x03f4, 0x07 },
  { 0x03f8, 0x07 }, { 0x03fc, 0x0c }, { 0x0404, 0x12 }, { 0x0408, 0x1a },
  { 0x040c, 0x1a }, { 0x0410, 0x3f }, { 0x0ce0, 0x68 }, { 0x0ce8, 0xd0 },
  { 0x0cf0, 0x87 }, { 0x0cf8, 0x70 }, { 0x0d00, 0x70 }, { 0x0d08, 0xa9 },
  { 0x1ce0, 0x68 }, { 0x1ce8, 0xd0 }, { 0x1cf0, 0x87 }, { 0x1cf8, 0x70 },
  { 0x1d00, 0x70 }, { 0x1d08, 0xa9 }, { 0x0a3c, 0xd0 }, { 0x0a44, 0xd0 },
  { 0x0a48, 0x01 }, { 0x0a4c, 0x0d }, { 0x0a54, 0xe0 }, { 0x0a5c, 0xe0 },
  { 0x0a64, 0xa8 }, { 0x1a3c, 0xd0 }, { 0x1a44, 0xd0 }, { 0x1a48, 0x01 },
  { 0x1a4c, 0x0d }, { 0x1a54, 0xe0 }, { 0x1a5c, 0xe0 }, { 0x1a64, 0xa8 },
};

EFI_STATUS
EFIAPI
Rk3576UsbDpPhyUsb3Bringup (
  IN  CONST RK3576_USBDP_PHY_BASES  *Bases       OPTIONAL,
  IN  BOOLEAN                       Flip,
  IN  BOOLEAN                       DpLanes,
  IN  UINTN                         LockPolls,
  OUT UINT32                        *LockStatus  OPTIONAL,
  OUT UINTN                         *PollsUsed   OPTIONAL
  )
{
  UINTN   Index;
  UINT32  Val;

  if (Bases == NULL) {
    Bases = &mPhysical;
  }

  Val = 0;
  if (LockStatus != NULL) {
    *LockStatus = 0;
  }

  if (PollsUsed != NULL) {
    *PollsUsed = 0;
  }

  if ((MmioRead32 (Bases->Pmu0Grf + PMU0_GRF_OSC_CON6) & CLK_PHY_REF_SRC_SEL) != 0) {
    // Only the 24 MHz table is carried; the other parent is cpll-derived.
    return EFI_UNSUPPORTED;
  }

  // Clocks on (the gates are set-to-gate).
  MmioWrite32 (Bases->Pmu1Cru + CRU_GATE_CON0,
               HIWORD (UDPHY_PCLK_GATE | UDPHY_IMMORTAL_GATE, 0));

  // rk_udphy_reset_assert_all(), then 10 ms.
  MmioWrite32 (Bases->Pmu1Cru + CRU_SOFTRST_CON00,
               HIWORD (UDPHY_RST_PMA_APB | UDPHY_RST_INIT,
                       UDPHY_RST_PMA_APB | UDPHY_RST_INIT));
  MmioWrite32 (Bases->Pmu1Cru + CRU_SOFTRST_CON01,
               HIWORD (UDPHY_RST_CMN | UDPHY_RST_LANE | UDPHY_RST_PCS_APB,
                       UDPHY_RST_CMN | UDPHY_RST_LANE | UDPHY_RST_PCS_APB));
  MicroSecondDelay (10000);

  // RX LFPS for USB, then step 1: power on the PMA, release the APB resets.
  MmioWrite32 (Bases->UsbDpPhyGrf + UDPHY_GRF_CON1, HIWORD (UDPHY_GRF_RX_LFPS, UDPHY_GRF_RX_LFPS));
  MmioWrite32 (Bases->UsbDpPhyGrf + UDPHY_GRF_CON1, HIWORD (UDPHY_GRF_LOW_PWRN, UDPHY_GRF_LOW_PWRN));
  MmioWrite32 (Bases->Pmu1Cru + CRU_SOFTRST_CON00, HIWORD (UDPHY_RST_PMA_APB, 0));
  MmioWrite32 (Bases->Pmu1Cru + CRU_SOFTRST_CON01, HIWORD (UDPHY_RST_PCS_APB, 0));

  // Step 2: init sequence and the 24 MHz reference clock.
  for (Index = 0; Index < ARRAY_SIZE (mUdphyInitSequence); Index++) {
    MmioWrite32 (Bases->Pma + mUdphyInitSequence[Index][0], mUdphyInitSequence[Index][1]);
  }

  for (Index = 0; Index < ARRAY_SIZE (mUdphy24mRefclkCfg); Index++) {
    MmioWrite32 (Bases->Pma + mUdphy24mRefclkCfg[Index][0], mUdphy24mRefclkCfg[Index][1]);
  }

  // Step 3: lane mux, as rk_udphy_set_typec_default_mapping():
  // unflipped, lanes 0/1 carry USB and 2/3 are muxed to DP; flipped, the
  // other way round. No DP lane is enabled.
  MmioAndThenOr32 (
    Bases->Pma + CMN_LANE_MUX_AND_EN_OFFSET,
    ~(UINT32)0xFF,
    Flip ? (CMN_DP_LANE_MUX_N (0) | CMN_DP_LANE_MUX_N (1))
         : (CMN_DP_LANE_MUX_N (2) | CMN_DP_LANE_MUX_N (3))
    );

  // DisplayPort Alt Mode entered (docs/usbc-dp.md): the DP half's init
  // reset released with the lanes muxed, as rk_udphy_init does for
  // UDPHY_MODE_DP_USB.  Its link rate, lane enables and drive levels come
  // later (UsbHcd's Rk3576UsbDpDpEnable, the OS's display driver).
  if (DpLanes) {
    MmioOr32 (Bases->Pma + CMN_DP_RSTN_OFFSET, CMN_DP_INIT_RSTN);
  }

  // Step 4: release init, 200 ns; step 5: release cmn and lane.
  MmioWrite32 (Bases->Pmu1Cru + CRU_SOFTRST_CON00, HIWORD (UDPHY_RST_INIT, 0));
  MicroSecondDelay (1);
  MmioWrite32 (Bases->Pmu1Cru + CRU_SOFTRST_CON01, HIWORD (UDPHY_RST_CMN | UDPHY_RST_LANE, 0));

  // Step 6: LCPLL lock. The RX CDR lock also needs a link partner, so it
  // is not required here.
  for (Index = 0; Index < LockPolls; Index++) {
    Val = MmioRead32 (Bases->Pma + CMN_ANA_LCPLL_DONE_OFFSET);
    if (((Val & CMN_ANA_LCPLL_AFC_DONE) != 0) && ((Val & CMN_ANA_LCPLL_LOCK_DONE) != 0)) {
      if (LockStatus != NULL) {
        *LockStatus = Val;
      }

      if (PollsUsed != NULL) {
        *PollsUsed = Index;
      }

      return EFI_SUCCESS;
    }

    MicroSecondDelay (200);
  }

  if (LockStatus != NULL) {
    *LockStatus = Val;
  }

  if (PollsUsed != NULL) {
    *PollsUsed = Index;
  }

  return EFI_TIMEOUT;
}

BOOLEAN
EFIAPI
Rk3576UsbDpPhyUsb3Locked (
  IN CONST RK3576_USBDP_PHY_BASES  *Bases  OPTIONAL
  )
{
  if (Bases == NULL) {
    Bases = &mPhysical;
  }

  return (MmioRead32 (Bases->Pma + CMN_ANA_LCPLL_DONE_OFFSET) &
          (CMN_ANA_LCPLL_AFC_DONE | CMN_ANA_LCPLL_LOCK_DONE)) ==
         (CMN_ANA_LCPLL_AFC_DONE | CMN_ANA_LCPLL_LOCK_DONE);
}
