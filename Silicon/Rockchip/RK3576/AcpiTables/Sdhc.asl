/** @file
 *
 *  Copyright (c) 2024, Mario Bălănică <mariobalanica02@gmail.com>
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include "AcpiTables.h"

//
// The UHS modes need 1.8 V signalling, and on RK3576 the BL31 these boards
// ship has no service to switch vqmmc (vccio_sd_s0, an RK806 PLDO): RK3588
// does it through a Rockchip SiP call into BL31. So by default no UHS, and
// "no-1-8-v" below.
//
// A board whose dwcmshc driver can set that PLDO itself over the PMIC's I2C
// bus defines SDMMC_VQMMC_RK806_PLDO (the PLDO number), and the I2C base and
// address, before including this file. Then the setup option "SD card UHS-I"
// (PcdSdUhs) makes the firmware patch SDUH to 1, and _DSD offers 1.8 V,
// SDR50 and SDR104 at up to 150 MHz (mainline DTS max-frequency for
// RK3576 SD), and names the regulator for the driver.
//
#ifndef SDMMC_VQMMC_RK806_PLDO
#define SDMMC_VQMMC_RK806_PLDO 0
#endif
#ifndef SDMMC_CAP_DDR50
#define SDMMC_CAP_DDR50 0
#endif
#ifndef SDMMC_CAP_SDR50
#define SDMMC_CAP_SDR50 0
#endif
#ifndef SDMMC_CAP_SDR104
#define SDMMC_CAP_SDR104 0
#endif

Scope (\_SB_) {
  Name (SDRM, 1) // SD slot is removable
#if SDMMC_VQMMC_RK806_PLDO
  Name (SDUH, 0) // 1 = UHS-I test mode, patched from setup (PcdSdUhs)
#endif

  Device (SDHC) {
    Name (_HID, "RKCPFE2C")
    Name (_UID, 0x0)
    Name (_CCA, 0x0)
    Name (_S1D, 0x1)
    Name (_S2D, 0x1)
    Name (_S3D, 0x1)
    Name (_S4D, 0x1)
    Name (_STA, 0xf)

    Method (_CRS, 0x0, Serialized) {
      Name (RBUF, ResourceTemplate () {
        Memory32Fixed (ReadWrite, 0x2a310000, 0x4000)
        Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 283 }

        // SDMMC_DET
        GpioIO (Shared, PullUp, 0, 0, IoRestrictionNone, "\\_SB.GPI0") { GPIO_PIN_PA7 }
        GpioInt (Edge, ActiveBoth, Shared, PullUp, 0, "\\_SB.GPI0") { GPIO_PIN_PA7 }
      })
      Return (RBUF)
    }

#if SDMMC_VQMMC_RK806_PLDO
    Method (_DSD, 0, NotSerialized) {
      If (SDUH) {
        Return (Package () {
          ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
          Package () {
            Package () { "compatible", Package () { "rockchip,rk3576-dw-mshc", "rockchip,rk3288-dw-mshc" } },
            Package () { "fifo-depth", 0x100 },
            Package () { "max-frequency", 150000000 },
            Package () { "bus-width", 4 },
            Package () { "cap-sd-highspeed", 1 },
            Package () { "sd-uhs-ddr50", 0 },
            Package () { "sd-uhs-sdr50", 1 },
            Package () { "sd-uhs-sdr104", 1 },
            Package () { "no-1-8-v", 0 },
            Package () { "broken-cd", FixedPcdGetBool (PcdRkSdmmcCardDetectBroken) },
            Package () { "rockchip,vqmmc-rk806-pldo", SDMMC_VQMMC_RK806_PLDO },
            Package () { "rockchip,vqmmc-rk806-i2c-base", SDMMC_VQMMC_RK806_I2C_BASE },
            Package () { "rockchip,vqmmc-rk806-i2c-addr", SDMMC_VQMMC_RK806_I2C_ADDR },
          }
        })
      }
      // Vita SD stall test: with UHS-I off, TF1 is held at Default Speed,
      // 25 MHz. High Speed (50 MHz, untuned) stalls writes on this card.
      Return (Package () {
        ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package () {
          Package () { "compatible", Package () { "rockchip,rk3576-dw-mshc", "rockchip,rk3288-dw-mshc" } },
          Package () { "fifo-depth", 0x100 },
          Package () { "max-frequency", 25000000 },
          Package () { "bus-width", 4 },
          Package () { "cap-sd-highspeed", 0 },
          Package () { "sd-uhs-ddr50", SDMMC_CAP_DDR50 },
          Package () { "sd-uhs-sdr50", SDMMC_CAP_SDR50 },
          Package () { "sd-uhs-sdr104", SDMMC_CAP_SDR104 },
          Package () { "no-1-8-v", 1 },
          Package () { "broken-cd", FixedPcdGetBool (PcdRkSdmmcCardDetectBroken) },
        }
      })
    }
#else
    Name (_DSD, Package () {
      ToUUID("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
      Package () {
        Package () { "compatible", Package () { "rockchip,rk3576-dw-mshc", "rockchip,rk3288-dw-mshc" } },
        Package () { "fifo-depth", 0x100 },
        Package () { "max-frequency", 200000000 },
        Package () { "bus-width", 4 },
        Package () { "cap-sd-highspeed", 1 },
        Package () { "sd-uhs-ddr50", SDMMC_CAP_DDR50 },
        Package () { "sd-uhs-sdr50", SDMMC_CAP_SDR50 },
        Package () { "sd-uhs-sdr104", SDMMC_CAP_SDR104 },
        Package () { "no-1-8-v", 1 },
        Package () { "broken-cd", FixedPcdGetBool (PcdRkSdmmcCardDetectBroken) },
      }
    })
#endif

    //
    // A child device that represents the SD card.
    //
    Device (SDMM) {
      Name (_ADR, 0x0)

      Method (_RMV) {
        Return (SDRM)
      }
    }
  }
}
