/** @file
 *
 *  [DSDT] Bluetooth half of the RG Vita Pro's RTL8852BE-VS module: a
 *  Realtek RTL8852BS core on UART6, Three-wire UART (H5) transport, for the
 *  rtkh5bt driver, which binds RKCP8852.
 *
 *  As on the TaishanPi 3M (Platform/LCKFB/TaishanPi3M/AcpiTables/
 *  Bluetooth.asl), Windows has no SerCx2 driver for the RK3576's
 *  DesignWare UART, so there is no UART device with the radio behind a
 *  UartSerialBusV2 connection: the Bluetooth device claims UART6's
 *  registers and interrupt and its driver runs the UART itself.
 *
 *  From rk3576.dtsi (uart6: serial@2ad90000, GIC_SPI 82, reg-shift 2,
 *  reg-io-width 4) and the Vita Pro's vendor device tree
 *  (wireless-bluetooth: bt_port /dev/ttyS6, BT,reset_gpio GPIO2 PB6,
 *  BT,wake_gpio GPIO2 PB5, BT,wake_host_irq GPIO2 PC1; &uart6 with the
 *  uart6m1 pins and CTS). The mainline rk3576-anbernic-rg-vita-pro.dts
 *  names PB5 enable and PB6 device-wake, the other way round; the driver
 *  raises and lowers both together, so either reading works.
 *
 *  Resources, in the order the driver expects them:
 *    0  Memory     UART6 registers
 *    1  Interrupt  UART6, SPI 82 = GSIV 114, level high
 *    2  GpioIo     BT_REG_ON, GPIO2 PB6 (pin 14 of GPI2), output, active high
 *    3  GpioIo     BT_WAKE, GPIO2 PB5 (pin 13 of GPI2), output, active high
 *
 *  HOST_WAKE (GPIO2 PC1, module to host) is not declared: the driver does
 *  not let the module sleep, and a GpioInt would be a second interrupt
 *  resource. RockchipPlatformLib.c sets the pins and the 24 MHz UART clock.
 *
 *  Linux is not affected: it boots from the device tree.
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include "AcpiTables.h"

Device (BTH0) {
  Name (_HID, "RKCP8852")
  Name (_UID, 0)
  Name (_DDN, "RTL8852BS Bluetooth (H5) on UART6")

  Method (_CRS, 0x0, Serialized) {
    Name (RBUF, ResourceTemplate () {
      Memory32Fixed (ReadWrite, 0x2AD90000, 0x100)
      Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 114 }
      GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
              "\\_SB.GPI2", 0, ResourceConsumer) { GPIO_PIN_PB6 }
      GpioIo (Exclusive, PullNone, 0, 0, IoRestrictionOutputOnly,
              "\\_SB.GPI2", 0, ResourceConsumer) { GPIO_PIN_PB5 }
    })
    Return (RBUF)
  }

  Name (_DSD, Package () {
    ToUUID ("daffd814-6eba-4d8c-8a91-bc9bbf4aa301"),
    Package () {
      Package () { "clock-frequency", 24000000 },   // sclk_uart6, RockchipPlatformLib.c
      Package () { "reg-shift", 2 },
      Package () { "reg-io-width", 4 },
    }
  })

  Method (_STA) { Return (0xf) }
}
