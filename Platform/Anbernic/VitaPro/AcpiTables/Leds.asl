// SPDX-License-Identifier: BSD-2-Clause-Patent

#include "AcpiTables.h"

DefinitionBlock ("Leds.aml", "SSDT", 2, "RKCP  ", "RKLED   ", 1)
{
  External (\_SB.GPI3, DeviceObj)

  Scope (\_SB) {
    Device (LEDS) {
      Name (_HID, "RKCP1ED0")
      Name (_CRS, ResourceTemplate () {
        GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
                "\\_SB.GPI3") { GPIO_PIN_PA4 } // Amber
        GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
                "\\_SB.GPI3") { GPIO_PIN_PA5 } // Green
        GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
                "\\_SB.GPI3") { GPIO_PIN_PA6 } // Red
      })
      Name (_DSD, Package () {
        ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
        Package () {
          Package () { "rockchip,led-active-low", Package () { 0, 0, 0 } },
          // Green is the power indicator. Charging and alarm need battery data.
          Package () { "rockchip,led-trigger", Package () { 0, 1, 0 } },
        }
      })
    }
  }
}
