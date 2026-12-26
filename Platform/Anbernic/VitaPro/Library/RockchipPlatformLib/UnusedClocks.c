/** @file
 *
 *  Clock gates of the RK3576 blocks the RG Vita Pro does not use, closed when
 *  the operating system takes over.
 *
 *  The loader leaves almost every clock running, and Windows has no clock
 *  framework to stop the ones nobody uses.  Linux on this board (the vendor's
 *  Android) gates them when it starts.  The 210 gates below are the
 *  ones that are off under Android and belong only to blocks that no
 *  Windows driver claims and the firmware does not use after the hand-off:
 *  camera (ISP, VICAP, VPSS, CSI), video encoders, JPEG, RGA, VDPP, EBC,
 *  Ethernet, CAN, SATA, the second PCIe and USB 3 controllers, UFS, DSMC,
 *  FlexBus, FSPI, I3C, the decompressor, eDP, DMA controller 1, the unused
 *  SAI, S/PDIF, PDM and ASRC blocks, I2C4/5/7/8/9, SPI0/2/3/4 and
 *  UART1-5 and 7-11.  A bus root is in the list only when nothing else
 *  below it runs.
 *
 *  Kept: I2C1 and I2C6 (the firmware uses them at runtime), UART0, UART6,
 *  SPI1, SAI1, SAI6 and S/PDIF TX3, DMA controllers 0 and 2, the eMMC, and
 *  everything of the display, GPU, video decoder, USB-C, PCIe0, timers,
 *  watchdogs and the PMU.
 *
 *  Done at ExitBootServices at TPL_CALLBACK, so the firmware's own drivers
 *  (XhciDxe stops the second USB 3 controller at TPL_NOTIFY) are finished
 *  with these blocks.  Tried from Windows first with a test driver: every
 *  device worked with all of them closed.
 *
 *  Bit names from Linux clk-rk3576.c; the list comes from
 *  woa-rockchip/tools/cruprobe.
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <Uefi.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Soc.h>

#include "UnusedClocks.h"

STATIC CONST struct {
  UINTN     Register;
  UINT16    Gates;
} mUnusedClockGates[] = {
  // clk_pdm0_src_top clk_pdm1_out clk_gmac0_125m_src clk_gmac1_125m_src
  // lclk_asrc_src_0 lclk_asrc_src_1
  { CRU_CLKGATE_CON (3), 0x0CE4 },
  // clk_gmac0_rmii_cru clk_gmac1_rmii_cru
  { CRU_CLKGATE_CON (5), 0x6000 },
  // mclk_pdm0_src_top
  { CRU_CLKGATE_CON (6), 0x0100 },
  // hclk_asrc_2ch_0 hclk_asrc_2ch_1 hclk_asrc_4ch_0 hclk_asrc_4ch_1
  // clk_asrc_2ch_0 clk_asrc_2ch_1 clk_asrc_4ch_0 clk_asrc_4ch_1
  // mclk_sai0_8ch_src mclk_sai0_8ch hclk_sai0_8ch hclk_spdif_rx0
  // mclk_spdif_rx0
  { CRU_CLKGATE_CON (7), 0xFFF8 },
  // hclk_spdif_rx1 mclk_spdif_rx1 mclk_sai2_2ch_src mclk_sai2_2ch
  // hclk_sai2_2ch mclk_sai3_2ch_src mclk_sai3_2ch hclk_sai3_2ch
  // mclk_sai4_2ch_src
  { CRU_CLKGATE_CON (8), 0xDD83 },
  // mclk_sai4_2ch hclk_sai4_2ch hclk_acdcdig_dsm mclk_acdcdig_dsm clk_pdm1
  // hclk_pdm1 mclk_pdm1 hclk_spdif_tx0 mclk_spdif_tx0 hclk_spdif_tx1
  // mclk_spdif_tx1
  { CRU_CLKGATE_CON (9), 0x1FBD },
  // hclk_can0 clk_can0 hclk_can1 clk_can1
  { CRU_CLKGATE_CON (11), 0x03C0 },
  // pclk_i2c4 pclk_i2c5 pclk_i2c7 pclk_i2c8 pclk_i2c9 clk_i2c4
  { CRU_CLKGATE_CON (12), 0x81D8 },
  // clk_i2c5 clk_i2c7 clk_i2c8 clk_i2c9 pclk_uart2 pclk_uart3 pclk_uart4
  // pclk_uart5
  { CRU_CLKGATE_CON (13), 0x781D },
  // pclk_uart7 pclk_uart8 pclk_uart9 pclk_uart10 pclk_uart11 sclk_uart2
  // sclk_uart3 sclk_uart4 sclk_uart5
  { CRU_CLKGATE_CON (14), 0x925F },
  // sclk_uart7 sclk_uart8 sclk_uart9 sclk_uart10 sclk_uart11 pclk_spi0
  // pclk_spi2
  { CRU_CLKGATE_CON (15), 0xAF20 },
  // pclk_spi3 pclk_spi4 clk_spi0 clk_spi2 clk_spi3 clk_spi4
  { CRU_CLKGATE_CON (16), 0x0077 },
  // aclk_decom pclk_decom dclk_decom
  { CRU_CLKGATE_CON (18), 0x0380 },
  // aclk_dmac1 hclk_i3c0 hclk_i3c1
  { CRU_CLKGATE_CON (19), 0x0284 },
  // clk_i3c0 clk_i3c1
  { CRU_CLKGATE_CON (20), 0x3000 },
  // sclk_fspi_x2 hclk_fspi
  { CRU_CLKGATE_CON (33), 0x00C0 },
  // aclk_usb3otg1 clk_ref_usb3otg1 clk_suspend_usb3otg1 aclk_mmu0
  // aclk_slv_mmu0
  { CRU_CLKGATE_CON (35), 0x2838 },
  // pclk_pcie1 clk_pcie1_aux aclk_pcie1_mst aclk_pcie1_slv aclk_pcie1_dbi
  { CRU_CLKGATE_CON (36), 0x0F80 },
  // clk_rxoob0 clk_rxoob1 aclk_sata0 aclk_sata1
  { CRU_CLKGATE_CON (37), 0x0033 },
  // pclk_csidphy1
  { CRU_CLKGATE_CON (40), 0x0004 },
  // aclk_gmac0 aclk_gmac1 pclk_gmac0 pclk_gmac1 clk_gmac1_ptp_ref
  // clk_gmac0_ptp_ref clk_gmac1_ptp_ref_src
  { CRU_CLKGATE_CON (42), 0xE780 },
  // clk_gmac0_ptp_ref_src sclk_fspi1_x2 hclk_fspi1 aclk_dsmc pclk_dsmc
  // clk_dsmc_sys hclk_hsgpio clk_hsgpio_tx clk_hsgpio_rx aclk_hsgpio
  { CRU_CLKGATE_CON (43), 0x3F99 },
  // aclk_ufs_root aclk_ufs_sys
  { CRU_CLKGATE_CON (47), 0x8001 },
  // aclk_vpu_mid_root hclk_vpu_root aclk_jpeg_root aclk_vpu_low_root
  // hclk_rga2e_0 aclk_rga2e_0 clk_core_rga2e_0
  { CRU_CLKGATE_CON (49), 0xE01E },
  // aclk_jpeg hclk_jpeg hclk_vdpp aclk_vdpp clk_core_vdpp hclk_rga2e_1
  // aclk_rga2e_1 clk_core_rga2e_1 hclk_ebc aclk_ebc
  { CRU_CLKGATE_CON (50), 0x0CFF },
  // hclk_vepu0_root aclk_vepu0_root hclk_vepu0 aclk_vepu0 clk_vepu0_core
  { CRU_CLKGATE_CON (51), 0x0073 },
  // pclk_vi_root dclk_vicap aclk_vicap hclk_vicap clk_isp_core
  // clk_isp_core_marvin clk_isp_core_vicap aclk_isp hclk_isp aclk_vpss
  { CRU_CLKGATE_CON (53), 0xBFC4 },
  // hclk_vpss clk_core_vpss pclk_csi_host_0 pclk_csi_host_1 pclk_csi_host_2
  // pclk_csi_host_3 pclk_csi_host_4 iclk_csihost01 iclk_csihost0
  { CRU_CLKGATE_CON (54), 0x0DF3 },
  // clk_vicap_i0clk clk_vicap_i1clk clk_vicap_i2clk clk_vicap_i3clk
  // clk_vicap_i4clk
  { CRU_CLKGATE_CON (59), 0x003E },
  // pclk_edp0 clk_edp0_24m clk_edp0_200m
  { CRU_CLKGATE_CON (64), 0xE000 },
  // mclk_sai5_8ch_src mclk_sai5_8ch hclk_sai5_8ch hclk_spdif_tx2
  // mclk_spdif_tx2 hclk_spdif_rx2 mclk_spdif_rx2
  { CRU_CLKGATE_CON (65), 0xE438 },
  // hclk_sai8_8ch mclk_sai8_8ch_src mclk_sai8_8ch
  { CRU_CLKGATE_CON (66), 0x0007 },
  // mclk_sai7_8ch_src mclk_sai7_8ch hclk_sai7_8ch hclk_spdif_tx4
  // hclk_spdif_tx5
  { CRU_CLKGATE_CON (67), 0x3700 },
  // hclk_sai9_8ch mclk_sai9_8ch_src mclk_sai9_8ch mclk_spdif_tx4
  // mclk_spdif_tx5
  { CRU_CLKGATE_CON (68), 0x3E00 },
  // hclk_vepu1_root
  { CRU_CLKGATE_CON (78), 0x0001 },
  // aclk_vepu1_root hclk_vepu1 aclk_vepu1 clk_vepu1_core
  { CRU_CLKGATE_CON (79), 0x0039 },
  // clk_ref_pcie1_phy
  { PHP_CRU_CLKGATE_CON (1), 0x0100 },
  // pclk_csidphy
  { PMU1CRU_BASE + 0x800, 0x0100 },
  // pclk_mphy clk_ref_ufs_clkout
  { PMU1CRU_BASE + 0x808, 0x0021 },
  // sclk_uart1 pclk_uart1 clk_pdm0 hclk_pdm0
  { PMU1CRU_BASE + 0x814, 0xA060 },
  // mclk_pdm0 clk_pdm0_out
  { PMU1CRU_BASE + 0x818, 0x0101 },
};

STATIC
VOID
EFIAPI
GateUnusedClocks (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINTN  Index;

  for (Index = 0; Index < ARRAY_SIZE (mUnusedClockGates); Index++) {
    MmioWrite32 (
      mUnusedClockGates[Index].Register,
      ((UINT32)mUnusedClockGates[Index].Gates << 16) | mUnusedClockGates[Index].Gates
      );
  }
}

VOID
VitaGateUnusedClocksAtExit (
  VOID
  )
{
  EFI_EVENT   Event;
  EFI_STATUS  Status;

  Status = gBS->CreateEvent (
                  EVT_SIGNAL_EXIT_BOOT_SERVICES,
                  TPL_CALLBACK,
                  GateUnusedClocks,
                  NULL,
                  &Event
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "VitaPro: unused clocks stay on: %r\n", Status));
  }
}
