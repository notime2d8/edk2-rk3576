/** @file
 *
 *  Clock gates of the RK3576 blocks the RG Vita Pro does not use, closed when
 *  the operating system takes over.
 *
 *  The loader leaves almost every clock running, and Windows has no clock
 *  framework to stop the ones nobody uses.  Linux on this board (the vendor's
 *  Android) gates them when it starts.  The 210 gates in
 *  VitaUnusedClocks.h are the ones that are off under Android and belong only
 *  to blocks that no Windows driver claims and the firmware does not use after the hand-off:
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

#include "../../Include/VitaUnusedClocks.h"
#include "UnusedClocks.h"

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
