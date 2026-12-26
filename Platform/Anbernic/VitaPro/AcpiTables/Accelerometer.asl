// SPDX-License-Identifier: BSD-2-Clause-Patent

Scope (I2C2) {
  Device (ACC0) {
    Name (_HID, "RKCP0A18")
    Name (_CRS, ResourceTemplate () {
      I2cSerialBusV2 (0x68, ControllerInitiated, 400000, AddressingMode7Bit,
                      "\\_SB.I2C2", 0, ResourceConsumer, , Exclusive)
    })
  }
}
