// SPDX-License-Identifier: BSD-2-Clause-Patent

#include "AcpiTables.h"

// TF2 uses the SoC's second DW MSHC with its native card-detect input.
Device (SDC1) {
  Name (_HID, "RKCPFE2C")
  Name (_UID, 1)
  Name (_CCA, 0)
  Name (_CRS, ResourceTemplate () {
    Memory32Fixed (ReadWrite, 0x2A320000, 0x4000)
    Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 284 }
  })

  Name (_DSD, Package () {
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

  Device (SDMM) {
    Name (_ADR, 0)
    Name (_RMV, 1)
  }
}
