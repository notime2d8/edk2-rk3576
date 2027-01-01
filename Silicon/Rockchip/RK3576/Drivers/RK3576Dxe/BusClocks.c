/** @file
 *
 *  Bus clocks that Linux sets when its clock driver starts, for an OS with
 *  no clock framework (Windows).
 *
 *  The loader sets the PLLs and leaves these dividers at lower rates, and
 *  one of them on another PLL.  Linux corrects them from the clock
 *  controller's node; nothing does when Windows starts, so the firmware does.
 *
 *  From mainline Linux (the vendor kernel has the same lines):
 *
 *    rk3576.dtsi, cru: clock-controller@27200000
 *      assigned-clocks       CLK_CPLL_DIV2, CLK_CPLL_DIV4, CLK_CPLL_DIV10,
 *                            FCLK_DDR_CM0_CORE, ACLK_PHP_ROOT
 *      assigned-clock-rates  500, 250, 100, 500 and 250 MHz
 *
 *    clk-rk3576.c, each a mux (0 gpll, 1 cpll) and a 5-bit divider
 *      CLKSEL_CON(0)   [11] [10:6]  clk_cpll_div10
 *      CLKSEL_CON(2)   [5]  [4:0]   clk_cpll_div4
 *      CLKSEL_CON(4)   [11] [10:6]  clk_cpll_div2
 *      CLKSEL_CON(77)  [5]  [4:0]   hclk_ddr_root (fclk_ddr_cm0_core is a
 *                                   gate on it)
 *      CLKSEL_CON(92)  [9]  [8:4]   aclk_php_root
 *
 *  What hangs on them: clk_cpll_div10 is the 100 MHz choice of every
 *  register bus (pclk_bus_root, pclk_top_root, pclk_php_root, ...), and only
 *  register buses use it; clk_cpll_div2 feeds aclk_center_low_root;
 *  aclk_php_root is the bus of the PCIe, SATA and second USB 3 controllers.
 *  Read on an RG Vita Pro before this file: 50, 125, 250 and 250 MHz from
 *  CPLL, and aclk_php_root 297 MHz from GPLL.
 *
 *  Linux picks CPLL for all five (clk_summary), and the divider is
 *  clk_set_rate()'s: the highest rate that does not exceed the one asked
 *  for.  CPLL is read back, not assumed.  Each clock is one register write,
 *  mux and divider together, before any driver uses PCIe.
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <Base.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Soc.h>

#include "BusClocks.h"

#define CPLL_CON0        (CRU_BASE + 0x1A0)
#define MODE_CON00       (CRU_BASE + 0x280)
#define CPLL_MODE_SHIFT  8
#define OSC_HZ           24000000U

typedef struct {
  UINT8     Sel;       /* CLKSEL_CON index */
  UINT8     MuxBit;
  UINT8     DivShift;
  UINT32    Hz;
} BUS_CLOCK;

STATIC CONST BUS_CLOCK  mBusClocks[] = {
  { 0,  11, 6, 100000000U },  /* clk_cpll_div10 */
  { 2,  5,  0, 250000000U },  /* clk_cpll_div4 */
  { 4,  11, 6, 500000000U },  /* clk_cpll_div2 */
  { 77, 5,  0, 500000000U },  /* hclk_ddr_root */
  { 92, 9,  4, 250000000U },  /* aclk_php_root */
};

STATIC
UINT32
CpllRate (
  VOID
  )
{
  UINT32  Con0;
  UINT32  Con1;
  UINT32  M;
  UINT32  P;
  UINT32  S;
  INT16   K;
  UINT64  Rate;

  Con0 = MmioRead32 (CPLL_CON0);
  Con1 = MmioRead32 (CPLL_CON0 + 4);
  K    = (INT16)(MmioRead32 (CPLL_CON0 + 8) & 0xFFFF);
  M    = Con0 & 0x3FF;
  P    = Con1 & 0x3F;
  S    = (Con1 >> 6) & 0x7;

  if ((((MmioRead32 (MODE_CON00) >> CPLL_MODE_SHIFT) & 0x3) != 1) ||
      ((Con0 & BIT15) != 0) || (M == 0) || (P == 0))
  {
    return 0;
  }

  Rate = MultU64x32 ((UINT64)OSC_HZ, M);
  if (K != 0) {
    Rate += DivS64x64Remainder (MultS64x64 ((INT64)OSC_HZ, K), 65536, NULL);
  }

  return (UINT32)DivU64x32 (Rate, P << S);
}

VOID
RK3576BusClocksInit (
  VOID
  )
{
  UINT32  Cpll;
  UINT32  Div;
  UINT32  Mask;
  UINTN   Index;

  Cpll = CpllRate ();
  if (Cpll == 0) {
    DEBUG ((DEBUG_ERROR, "RK3576Dxe: bus clocks left alone: CPLL is not running\n"));
    return;
  }

  for (Index = 0; Index < ARRAY_SIZE (mBusClocks); Index++) {
    Div = (Cpll + mBusClocks[Index].Hz - 1) / mBusClocks[Index].Hz;
    if (Div > 32) {
      Div = 32;
    }

    Mask = (1U << mBusClocks[Index].MuxBit) | (0x1FU << mBusClocks[Index].DivShift);
    MmioWrite32 (
      CRU_CLKSEL_CON (mBusClocks[Index].Sel),
      (Mask << 16) | (1U << mBusClocks[Index].MuxBit) |
      ((Div - 1) << mBusClocks[Index].DivShift)
      );
  }

  DEBUG ((DEBUG_ERROR, "RK3576Dxe: bus clocks set from CPLL %u Hz\n", Cpll));
}
