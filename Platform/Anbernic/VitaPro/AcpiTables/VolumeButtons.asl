// SPDX-License-Identifier: BSD-2-Clause-Patent

Device (VOL0) {
  Name (_HID, "ACPI0011")
  Name (_CRS, ResourceTemplate () {
    GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0,
             "\\_SB.GPI3") { GPIO_PIN_PD2 } // Volume Up
    GpioInt (Edge, ActiveBoth, Exclusive, PullUp, 0,
             "\\_SB.GPI3") { GPIO_PIN_PD1 } // Volume Down
  })

  Name (_DSD, Package () {
    ToUUID ("FA6BD625-9CE8-470D-A2C7-B3CA36C4282E"),
    Package () {
      Package () { 0, 1, 0, 0x01, 0x0D },    // Portable Device Control
      Package () { 1, 0, 1, 0x0C, 0xE9 },    // Volume Increment
      Package () { 1, 1, 1, 0x0C, 0xEA },    // Volume Decrement
    },
  })
}
