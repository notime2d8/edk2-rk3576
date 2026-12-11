/** @file

  The USB3 half of the RK3576 USB/DP combo PHY (the PHY behind DRD0's U3
  port), brought up the way phy-rockchip-usbdp.c rk_udphy_init() does for
  UDPHY_MODE_USB.

  MMIO and stalls only, no DEBUG output and no boot services: UsbHcdInitDxe
  runs it at boot and in its ExitBootServices notification, and a runtime
  driver may run it under the OS with register blocks it mapped for runtime
  (RK3576_USBDP_PHY_BASES, converted at SetVirtualAddressMap).

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#ifndef RK3576_USBDP_PHY_LIB_H_
#define RK3576_USBDP_PHY_LIB_H_

#include <Uefi/UefiBaseType.h>

#define RK3576_PMU1CRU_BASE           0x27220000UL
#define RK3576_PMU1CRU_GATE_CON0      (RK3576_PMU1CRU_BASE + 0x800)
#define RK3576_PMU1CRU_SOFTRST_CON00  (RK3576_PMU1CRU_BASE + 0xA00)
#define RK3576_PMU1CRU_SOFTRST_CON01  (RK3576_PMU1CRU_BASE + 0xA04)

#define UDPHY_PCLK_GATE               BIT12   // PCLK_USBDPPHY
#define UDPHY_IMMORTAL_GATE           BIT15   // CLK_USBDP_COMBO_PHY_IMMORTAL
#define UDPHY_RST_PMA_APB             BIT12   // SRST_P_USBDPPHY, SOFTRST_CON00
#define UDPHY_RST_INIT                BIT15   // SRST_USBDP_COMBO_PHY_INIT, SOFTRST_CON00
#define UDPHY_RST_CMN                 BIT0    // SOFTRST_CON01
#define UDPHY_RST_LANE                BIT1    // SOFTRST_CON01
#define UDPHY_RST_PCS_APB             BIT2    // SOFTRST_CON01

#define RK3576_PMU0_GRF_BASE          0x26024000UL
#define RK3576_PMU0_GRF_OSC_CON6      (RK3576_PMU0_GRF_BASE + 0x18)
#define CLK_PHY_REF_SRC_SEL           BIT4    // 0 = xin24m

#define RK3576_USBDPPHY_GRF_BASE      0x2602C000UL
#define RK3576_USBDPPHY_GRF_CON1      (RK3576_USBDPPHY_GRF_BASE + 0x0004)
#define UDPHY_GRF_LOW_PWRN            BIT13
#define UDPHY_GRF_RX_LFPS             BIT14

#define RK3576_UDPHY_BASE             0x2B010000UL
#define RK3576_UDPHY_SIZE             0x10000UL
#define RK3576_UDPHY_PMA              (RK3576_UDPHY_BASE + 0x8000)
#define CMN_LANE_MUX_AND_EN_OFFSET    0x0288
#define CMN_DP_LANE_MUX_N(n)          (1U << ((n) + 4))
#define CMN_ANA_LCPLL_DONE_OFFSET     0x0350
#define CMN_ANA_LCPLL_LOCK_DONE       BIT7
#define CMN_ANA_LCPLL_AFC_DONE        BIT6

#define CMN_DP_RSTN_OFFSET            0x038C
#define CMN_DP_INIT_RSTN              BIT3

//
// Where the four register blocks are. A caller that runs before
// SetVirtualAddressMap passes NULL for the physical addresses above.
//
typedef struct {
  UINTN    Pmu1Cru;       // RK3576_PMU1CRU_BASE
  UINTN    Pmu0Grf;       // RK3576_PMU0_GRF_BASE
  UINTN    UsbDpPhyGrf;   // RK3576_USBDPPHY_GRF_BASE
  UINTN    Pma;           // RK3576_UDPHY_PMA
} RK3576_USBDP_PHY_BASES;

/**
  Bring up the USB3 half of the USBDP PHY once: every PHY reset asserted,
  the init and 24 MHz reference clock tables, the lane mux for the plug
  orientation, resets released, then the LCPLL lock polled every 200 us.

  The caller keeps the controller off the PIPE clock for the duration (the
  USB GRF's U3 port disable) whenever something may read the SuperSpeed
  port's registers.

  @param[in]  Bases       Register blocks, NULL for the physical addresses.
  @param[in]  Flip        TRUE: the plug is on CC2 (USB on lanes 2/3).
  @param[in]  DpLanes     TRUE: also release the DisplayPort half's init reset.
  @param[in]  LockPolls   200 us polls to wait for the lock.
  @param[out] LockStatus  The last CMN_ANA_LCPLL_DONE value read. May be NULL.
  @param[out] PollsUsed   Polls before the lock was seen. May be NULL.

  @retval EFI_SUCCESS      LCPLL locked.
  @retval EFI_UNSUPPORTED  The reference clock is not xin24m; PHY not touched.
  @retval EFI_TIMEOUT      No lock.
**/
EFI_STATUS
EFIAPI
Rk3576UsbDpPhyUsb3Bringup (
  IN  CONST RK3576_USBDP_PHY_BASES  *Bases       OPTIONAL,
  IN  BOOLEAN                       Flip,
  IN  BOOLEAN                       DpLanes,
  IN  UINTN                         LockPolls,
  OUT UINT32                        *LockStatus  OPTIONAL,
  OUT UINTN                         *PollsUsed   OPTIONAL
  );

/**
  @param[in]  Bases  Register blocks, NULL for the physical addresses.

  @retval TRUE  The LCPLL is locked now.
**/
BOOLEAN
EFIAPI
Rk3576UsbDpPhyUsb3Locked (
  IN CONST RK3576_USBDP_PHY_BASES  *Bases  OPTIONAL
  );

#endif
