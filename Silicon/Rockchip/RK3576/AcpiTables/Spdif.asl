/** @file
 *
 *  spdif_tx3, the SPDIF transmitter that feeds the DisplayPort controller
 *  (USB-C DisplayPort Alt Mode audio).
 *
 *  Driver: rk3xi2sbus and csaudiork3x in the woa-rk3576 fork, the pair that
 *  runs SAI6 for HDMI (Sai.asl), which is why the device carries the SAI
 *  bus driver's _HID.  "rockchip,spdif" = 1 makes csaudiork3x program the
 *  block as a Rockchip SPDIF transmitter instead of a SAI, and
 *  "rockchip,tplg" = "dp" makes it publish one fixed-format render endpoint
 *  ("Rockchip DisplayPort", 48 kHz, 2 channels) that stays unplugged until
 *  the display driver (wddm-mali-g52, DpAudio) reports a DisplayPort sink
 *  with audio.  The display driver also sets up the controller's audio input
 *  and packets after each of its DisplayPort mode sets.
 *
 *  From the vendor kernel's rk3576.dtsi and the RG Vita Pro's board file:
 *
 *    spdif_tx3: spdif-tx@27ea0000 {
 *      compatible = "rockchip,rk3576-spdif", "rockchip,rk3568-spdif";
 *      reg = <0x0 0x27ea0000 0x0 0x1000>;
 *      interrupts = <GIC_SPI 198 IRQ_TYPE_LEVEL_HIGH>;     GSIV 230
 *      clocks = <&cru MCLK_SPDIF_TX3>, <&cru HCLK_SPDIF_TX3>;
 *      dmas = <&dmac2 29>;  dma-names = "tx";
 *      power-domains = <&power RK3576_PD_VO1>;
 *    };
 *    dp0_sound: rockchip,cpu = <&spdif_tx3>, rockchip,codec = <&dp0>.
 *
 *  Request 29 is above DMAC2's channel count: pl330dma 1.0.0.15 or later
 *  gives such a request a free channel.
 *
 *  Nothing in ACPI sets the clocks.  The firmware does, at ExitBootServices
 *  (DwHdmiQpAudio.c, PcdDpAudioPreset): clk_audio_frac_1 = 24.576 MHz,
 *  mclk_spdif_tx3 = clk_audio_frac_1 / 1 and the two spdif_tx3 gates open,
 *  so "rockchip,mclk-fs" is 512, as on the vendor boards (the DisplayPort
 *  controller samples the SPDIF signal with this clock; 256 was silent).
 *
 *  _STA reports the device only when all of this holds, each of which a
 *  register access to the block needs:
 *
 *    CRU CLKSEL_CON160 [10:0] = 0x200   what the firmware writes; the reset
 *                                       value is the 24 MHz oscillator / 2
 *    CRU GATE_CON67 bits 2, 11, 14 = 0  hclk_vo1_root, hclk_spdif_tx3 and
 *                                       mclk_spdif_tx3 running
 *    PMU 0x570 bit 14 = 1               PD_VO1 is on: the firmware powers it
 *                                       only when it entered DisplayPort Alt
 *                                       Mode ("USB-C DisplayPort" in setup,
 *                                       UsbHcd.c Rk3576Vo1PowerOn)
 *
 *  So a boot without a DisplayPort partner on the USB-C port publishes
 *  nothing, and no hot-plug adds it later.
 *
 *  NOT RUN WITH ANY OPERATING SYSTEM.  It compiles.
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include "AcpiTables.h"

Device (SPD3) {
  Name (_HID, "RKCP3004")
  Name (_UID, 13)
  Name (_CCA, 0)

  Method (_STA, 0, Serialized) {
    OperationRegion (CRUS, SystemMemory, 0x27200580, 0x4)
    Field (CRUS, DWordAcc, NoLock, Preserve) {
      C160, 32
    }

    OperationRegion (CRUG, SystemMemory, 0x2720090C, 0x4)
    Field (CRUG, DWordAcc, NoLock, Preserve) {
      G067, 32
    }

    OperationRegion (PMUS, SystemMemory, 0x27380570, 0x4)
    Field (PMUS, DWordAcc, NoLock, Preserve) {
      PDST, 32
    }

    If (((C160 & 0x7FF) == 0x200) && ((G067 & 0x4804) == 0) && ((PDST & 0x4000) != 0)) {
      Return (0xF)
    }
    Return (0x0)
  }

  Method (_CRS, 0x0, Serialized) {
    Name (RBUF, ResourceTemplate () {
      Memory32Fixed (ReadWrite, 0x27EA0000, 0x1000)
      Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 230 }
    })
    Return (RBUF)
  }

  Name (_DSD, Package () {
    ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
    Package () {
      Package (2) { "rockchip,dma", "DMA2" },
      Package (2) { "rockchip,tx", 29 },
      Package (2) { "rockchip,tplg", "dp" },
      Package (2) { "rockchip,spdif", 1 },
      // mclk_spdif_tx3 / fs, as the firmware sets it.  The driver derives
      // the bit-clock divider (mclk / 128 fs) from it.
      Package (2) { "rockchip,mclk-fs", 512 },
    }
  })

  Name (_DEP, Package () { \_SB.DMA2 })
}
