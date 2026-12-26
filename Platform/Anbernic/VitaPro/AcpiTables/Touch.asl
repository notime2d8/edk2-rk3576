// SPDX-License-Identifier: BSD-2-Clause-Patent

Scope (I2C0) {
  Device (TCH0) {
    Name (_HID, "RKCP0A12")
    Name (_CRS, ResourceTemplate () {
      I2cSerialBusV2 (0x70, ControllerInitiated, 400000,
                      AddressingMode7Bit, "\\_SB.I2C0",
                      0, ResourceConsumer, , Exclusive)
      // The controller's attention line: low while a report waits to be
      // read (rk3576-rg-vita-pro.dts: interrupts = <RK_PC5 IRQ_TYPE_LEVEL_LOW>).
      // Falling edge here: the driver's handler runs at passive level and
      // a level that would not release must not be able to hold a core.
      // vitarmi 1.0.0.15 and later use it; older ones keep polling.
      GpioInt (Edge, ActiveLow, Exclusive, PullUp, 0,
               "\\_SB.GPI0") { GPIO_PIN_PC5 }
    })
  }
}
