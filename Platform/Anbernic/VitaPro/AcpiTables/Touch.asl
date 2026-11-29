// SPDX-License-Identifier: BSD-2-Clause-Patent

Scope (I2C0) {
  Device (TCH0) {
    Name (_HID, "RKCP0A12")
    Name (_CRS, ResourceTemplate () {
      I2cSerialBusV2 (0x70, ControllerInitiated, 400000,
                      AddressingMode7Bit, "\\_SB.I2C0",
                      0, ResourceConsumer, , Exclusive)
    })
  }
}
