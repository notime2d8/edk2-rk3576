// SPDX-License-Identifier: BSD-2-Clause-Patent

Scope (SPI1) {
  Device (PAD0) {
    Name (_HID, "RKCP0A17")
    Name (_CRS, ResourceTemplate () {
      SpiSerialBusV2 (0, PolarityLow, FourWireMode, 8, ControllerInitiated,
                      1400000, ClockPolarityLow, ClockPhaseFirst,
                      "\\_SB.SPI1", 0, ResourceConsumer, , Exclusive)
      // GPIO3 pins in ascending order. The driver maps these active-low bits.
      GpioIo (Exclusive, PullUp, 0, 0, IoRestrictionInputOnly,
              "\\_SB.GPI3", 0, ResourceConsumer) {
        GPIO_PIN_PA7, GPIO_PIN_PB0, GPIO_PIN_PB1, GPIO_PIN_PB2,
        GPIO_PIN_PB3, GPIO_PIN_PB4, GPIO_PIN_PB5, GPIO_PIN_PB6,
        GPIO_PIN_PB7, GPIO_PIN_PC0, GPIO_PIN_PC1, GPIO_PIN_PC2,
        GPIO_PIN_PC3, GPIO_PIN_PC4, GPIO_PIN_PD3, GPIO_PIN_PD6,
        GPIO_PIN_PD7
      }
      // Rumble motor: PWM2 channel 7 (GPIO2_D7). The firmware starts it at
      // 50 us and 0 duty; vitapad sets the duty from XInput rumble.
      Memory32Fixed (ReadWrite, 0x2ADE7000, 0x1000)
    })
  }
}
