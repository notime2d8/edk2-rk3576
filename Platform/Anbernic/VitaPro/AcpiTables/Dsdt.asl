// SPDX-License-Identifier: BSD-2-Clause-Patent

#include "AcpiTables.h"

DefinitionBlock ("Dsdt.aml", "DSDT", 2, "RKCP  ", "RKVITA  ", 1)
{
  Scope (\_SB_)
  {
    include ("Cpu.asl")

    // Primary microSD uses SDMMC0 and active-low hardware card detect
    // on GPIO0_A7. Firmware keeps the GPIO0_B6 supply switch asserted.
    // Its pad supply, vccio_sd_s0, is RK806 PLDO5 on I2C1 at 0x23: the
    // dwcmshc driver sets it for UHS-I when setup enables "SD card UHS-I".
    // GPIO0_B6 also powers the second slot (SDMMC1), so the OS never
    // switches it.
#define SDMMC_VQMMC_RK806_PLDO      5
#define SDMMC_VQMMC_RK806_I2C_BASE  0x2AC40000
#define SDMMC_VQMMC_RK806_I2C_ADDR  0x23
    include ("Gpio.asl")
    include ("Sdhc.asl")
    include ("Tf2.asl")

    // The internal 64 GB eMMC. Only the operating system drives it: the
    // firmware has no eMMC driver (RK_EMMC_ENABLE) and does not start from it.
    // Its clocks and pins: ConfigureEmmc in RockchipPlatformLib.c.
    include ("Emmc.asl")

    // The Wi-Fi endpoint is on PCIe0. ACPI checks for a trained root bridge.
    include ("Pcie.asl")

    // Bluetooth: the RTL8852BE-VS module's RTL8852BS core on UART6 (H5),
    // with BT_REG_ON and BT_WAKE on GPIO2. Bluetooth.asl says why there is
    // no separate UART device.
    include ("Bluetooth.asl")
    include ("Thermal.asl")

#include "VolumeButtons.asl"

#define BOARD_SPI1_ONLY
#include "Spi.asl"
#include "Gamepad.asl"

#define BOARD_I2C3_ONLY
#define BOARD_I2C0_ENABLE
// The RK806 power button is attached to I2C1.
#define BOARD_I2C1_ENABLE
#define BOARD_I2C2_ENABLE
#include "I2c.asl"
#include "Touch.asl"
#include "Accelerometer.asl"

    // CPU frequency and voltage scaling for the Windows governor (vitacpufreq).
#include "CpuFreq.asl"

    // The Windows battery driver reads telemetry through UEFI runtime services.
    // I2C6 is private to firmware so that the RTC shares the same bus lock.
    Device (VBAT) {
      Name (_HID, "RKCP0A19")
      Name (_UID, Zero)
    }

    // The clock chip on I2C6, so that Windows can set it.
    include ("Clock.asl")

#if FixedPcdGetBool (PcdAnalogAudioPreset) || FixedPcdGetBool (PcdHdmiAudioPreset)
    // SAI1 M0 drives the ES8388 and uses DMA0 requests 2 and 3. SAI6, the
    // HDMI audio interface, uses DMA2 requests 4 and 5 (Sai.asl).
#define BOARD_DMA0_ONLY
#if FixedPcdGetBool (PcdHdmiAudioPreset)
#define BOARD_DMA2_ENABLE
#endif
#include "Dma.asl"
#endif

#if FixedPcdGetBool (PcdHdmiAudioPreset)
    // SAI6 feeds the HDMI controller's I2S input (mainline rk3576.dtsi
    // hdmi_sound; the Vita Pro vendor kernel's hdmi-sound on &sai6). The
    // firmware sets its 12.288 MHz mclk and the controller's audio path at
    // ExitBootServices (DwHdmiQpAudio.c); _STA reports SAI6 only when that
    // clock is there. woa-rk3576's rk3xi2sbus and csaudiork3x publish one
    // fixed-format HDMI render endpoint ("rockchip,tplg" = "hdmi"); the
    // Mali display driver programs the controller again after each of its
    // own mode sets and reports HDMI presence to csaudiork3x.
    include ("Sai.asl")
#endif

#if FixedPcdGetBool (PcdHdmiAudioPreset) && FixedPcdGetBool (PcdDpAudioPreset)
    // spdif_tx3 feeds the DisplayPort controller's SPDIF input (the vendor
    // kernel's dp0_sound) and uses DMA2 request 29. Off by default
    // (VITA_DP_AUDIO_TEST); the device reports itself only on a boot that
    // entered DisplayPort Alt Mode (Spdif.asl). The same two woa-rk3576
    // drivers publish a "Rockchip DisplayPort" render endpoint, which the
    // Mali display driver marks plugged while it sends audio on the link.
    include ("Spdif.asl")
#endif

#if FixedPcdGetBool (PcdAnalogAudioPreset)
#define BOARD_SAI1_TX_ROUTE       0x0123
#define BOARD_SAI1_RX_ROUTE       0x0123
    include ("Sai1.asl")

#define BOARD_CODEC_I2C           "\\_SB.I2C3"
#define BOARD_CODEC_I2C_ADDR      0x10
#define BOARD_CODEC_GPIO          "\\_SB.GPI4"
#define BOARD_CODEC_GPIO_PIN      GPIO_PIN_PA4
#define BOARD_CODEC_AMP_GPIO      "\\_SB.GPI0"
#define BOARD_CODEC_AMP_GPIO_PIN  GPIO_PIN_PC3
#define BOARD_CODEC_OUTPUT_ROUTE  1
// Headset mic on LINPUT1 with RINPUT1 as its reference, recorded differentially as the Linux HAL does. Measured
// 2026-12-04 on Windows: speech peaked 20001 of 32767 differentially against 11397 single-ended (1), and es8323's
// mic ALC only runs with 3.
#define BOARD_CODEC_INPUT_SELECT  3
#define BOARD_CODEC_AW87391_PAIR
    Scope (I2C3) {
      include ("Es8388.asl")
    }
#endif

    // Windows delegates the Type-C power policy to the firmware that owns I2C6.
    Device (USBC) {
      Name (_HID, "RKCP0A1A")
      Name (_UID, Zero)
      // The port controller's ALERT line (rk3576-rg-vita-pro.dts: husb311
      // interrupts = <RK_PD1 IRQ_TYPE_LEVEL_LOW>): low while a Power
      // Delivery message or its result waits. The firmware still does the
      // reading; vitausbc 0.4.0.0 and later only take the falling edge as
      // the moment to call it, instead of calling every 3 ms (older ones
      // keep polling). An edge, as for the touch line: a level that would
      // not release must not be able to hold a core.
      Name (_CRS, ResourceTemplate () {
        GpioInt (Edge, ActiveLow, Exclusive, PullUp, 0,
                 "\\_SB.GPI0") { GPIO_PIN_PD1 }
      })
    }

#define XHC0_REQUIRE_U3_PHY
#include "Usb3Host0.asl"

    // The Mali driver inherits the GOP's native scanout and rotates the
    // Windows desktop. PWM1 channel 3 identifies the internal panel.
    include ("Display.asl")
#define GPU0_BACKLIGHT_PWM_BASE 0x2ADD3000
    include ("Gpu.asl")
  }
}
