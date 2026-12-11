// SPDX-License-Identifier: BSD-2-Clause-Patent

#include "AcpiTables.h"

// TF2 uses the SoC's second DW MSHC. Card detect is GPIO1_C3 (active low),
// kept on the controller's detect function so CDETECT reads the card. The
// controller's own detect interrupt missed cards put in while Windows ran,
// so Windows' SD bus driver also watches the pin through the GpioInt below,
// as it does TF1's in Sdhc.asl.
Device (SDC1) {
  Name (_HID, "RKCPFE2C")
  Name (_UID, 1)
  Name (_CCA, 0)
  Name (_CRS, ResourceTemplate () {
    Memory32Fixed (ReadWrite, 0x2A320000, 0x4000)
    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 284 }

    // SDMMC1_DET
    GpioIO (Shared, PullUp, 0, 0, IoRestrictionNone, "\\_SB.GPI1") { GPIO_PIN_PC3 }
    // 200 ms debounce (units of 10 us; rk3xgpio 1.0.0.2 has GpioClx emulate
    // it). Without it sdport set D: up from scratch several times in every
    // ten minutes of GPU load with the card in place, and once at 148.5 MHz
    // that never finished (D: froze). Android: card-detect-delay = 800.
    GpioInt (Edge, ActiveBoth, Shared, PullUp, 20000, "\\_SB.GPI1") { GPIO_PIN_PC3 }
  })

  //
  // With "SD card UHS-I (test)" on (\_SB.SDUH, Sdhc.asl), TF2 is offered
  // 1.8 V, SDR50 and SDR104 too. Its I/O supply, vcc_sdio, is a GPIO switch:
  // GPIO0_B4 (SWPORT_DR_L bit 12 at 0x27320000), high = 3.3 V, low = 1.8 V.
  // ConfigureTf2 sets it to 3.3 V at every boot.
  //
  Method (_DSD, 0, NotSerialized) {
    If (\_SB.SDUH) {
      Return (Package () {
        ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package () {
          Package () { "compatible", Package () { "rockchip,rk3576-dw-mshc" } },
          Package () { "fifo-depth", 0x100 },
          Package () { "max-frequency", 150000000 },
          Package () { "bus-width", 4 },
          Package () { "cap-sd-highspeed", 1 },
          Package () { "no-1-8-v", 0 },
          Package () { "no-mmc", 1 },
          Package () { "no-sdio", 1 },
          Package () { "sd-uhs-sdr50", 1 },
          Package () { "sd-uhs-sdr104", 1 },
          Package () { "rockchip,vqmmc-gpio-reg", 0x27320000 },
          Package () { "rockchip,vqmmc-gpio-bit", 12 },
          Package () { "rockchip,vqmmc-gpio-3v3-level", 1 },
        }
      })
    }
    Return (Package () {
      ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
      Package () {
        Package () { "compatible", Package () { "rockchip,rk3576-dw-mshc" } },
        Package () { "fifo-depth", 0x100 },
        Package () { "max-frequency", 50000000 },
        Package () { "bus-width", 4 },
        Package () { "cap-sd-highspeed", 1 },
        Package () { "no-1-8-v", 1 },
        Package () { "no-mmc", 1 },
        Package () { "no-sdio", 1 },
      }
    })
  }
  Device (SDMM) {
    Name (_ADR, 0)
    Name (_RMV, 1)
  }
}
