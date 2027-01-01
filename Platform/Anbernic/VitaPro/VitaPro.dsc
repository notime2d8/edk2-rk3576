# SPDX-License-Identifier: BSD-2-Clause-Patent

[Defines]
  PLATFORM_NAME                   = VitaPro
  PLATFORM_VENDOR                 = Anbernic
  PLATFORM_GUID                   = 92837b92-f67f-4cbf-92a9-4e16826e3508
  PLATFORM_VERSION                = 0.1
  DSC_SPECIFICATION               = 0x00010019
  OUTPUT_DIRECTORY                = Build/$(PLATFORM_NAME)
  PLATFORM_DIRECTORY              = Platform/$(PLATFORM_VENDOR)/$(PLATFORM_NAME)
  SUPPORTED_ARCHITECTURES         = AARCH64
  BUILD_TARGETS                   = DEBUG|RELEASE
  SKUID_IDENTIFIER                = DEFAULT
  FLASH_DEFINITION                = Silicon/Rockchip/RK3576/RK3576.fdf
  RK_PLATFORM_FVMAIN_MODULES      = $(PLATFORM_DIRECTORY)/VitaPro.Modules.fdf.inc
  FIRMWARE_VER                    = "0.1"

  DEFINE RK_SD_ENABLE              = TRUE
  # SD-only firmware. Keep the eMMC board support available for a future build.
  DEFINE RK_EMMC_ENABLE            = FALSE
  DEFINE RK_RTC8563_ENABLE         = TRUE
  DEFINE RK_NOR_FLASH_ENABLE       = FALSE
  DEFINE RK_FVB_ENABLE             = TRUE
  DEFINE RK_STATUS_LED_ENABLE      = FALSE
  DEFINE RK_860X_REGULATOR_ENABLE  = FALSE
  DEFINE RK3576_GMAC_ENABLE        = FALSE
  DEFINE RK3576_PCIE_ENABLE        = TRUE
# HDMI (boot screen, HDMI audio clock at ExitBootServices) and its 837.5 mV
# NLDO3 rail are on by default since December 4, 2026: the daily firmware was
# built with "hdmi-nldo3-test" by hand, and builds without it lost both.
!ifndef RK_DW_HDMI_QP_ENABLE
  DEFINE RK_DW_HDMI_QP_ENABLE      = TRUE
!endif
!ifndef VITA_HDMI_NLDO3_TEST
  DEFINE VITA_HDMI_NLDO3_TEST      = TRUE
!endif
  # CPU rails at boot (scripts/build.sh reads VITA_CPU_TEST from the
  # environment): CPU1800RAILS, the default, raises BUCK1 and BUCK3 to at
  # least 875 mV and then sets 1800 MHz; the CPU speed governor
  # (CpuFreq.asl, vitacpufreq) needs it, because it can leave a rail as low
  # as 725 mV and the RK806 keeps that across a SoC-only reset.  NONE
  # (1800 MHz at the inherited rails) and CPU1608 (both clusters at
  # 1608 MHz) are the older tests.  CPU1800RAILS and CPU1608 log the rails
  # at boot to the NV variable VitaCpuRailLog.
!ifndef VITA_CPU_TEST
  DEFINE VITA_CPU_TEST             = CPU1800RAILS
!endif
  DEFINE RK_DISPLAY_ENABLE         = TRUE
  DEFINE RK_DW_MIPI_DSI2_ENABLE    = TRUE
!ifndef VITA_USB_LATE_ATTACH_TEST
  DEFINE VITA_USB_LATE_ATTACH_TEST = TRUE
!endif
  # DisplayPort audio (on since 2026-12-08, not yet run on hardware): the
  # spdif_tx3 clock and its ACPI device, see below.
!ifndef VITA_DP_AUDIO_TEST
  DEFINE VITA_DP_AUDIO_TEST        = TRUE
!endif
  DEFINE RK_USB_ENABLE             = TRUE
  DEFINE RK_I2C_ENABLE             = TRUE
  DEFINE RK_AMD_GOP_ENABLE          = FALSE
  DEFINE RK_X86_EMULATOR_ENABLE    = FALSE
  DEFINE RK_PLATFORM_SMBIOS_ENABLE = TRUE
  DEFINE SECURE_BOOT_ENABLE        = TRUE
  DEFINE NETWORK_ENABLE            = FALSE
  DEFINE RK_REALTEK_UNDI_ENABLE    = FALSE

!include Silicon/Rockchip/RK3576/RK3576Base.dsc.inc

[LibraryClasses.common]
  RockchipPlatformLib|$(PLATFORM_DIRECTORY)/Library/RockchipPlatformLib/RockchipPlatformLib.inf

!ifdef VITA_HDMI_NLDO3_TEST
!if $(VITA_HDMI_NLDO3_TEST) == TRUE
[BuildOptions]
  GCC:*_*_AARCH64_CC_FLAGS = -DVITA_HDMI_NLDO3_TEST
!endif
!endif

[PcdsFixedAtBuild.common]
  gRockchipTokenSpaceGuid.PcdPlatformName|"RG Vita Pro"
  gRockchipTokenSpaceGuid.PcdPlatformVendorName|"Anbernic"
  gRockchipTokenSpaceGuid.PcdFamilyName|"RG"
  gRockchipTokenSpaceGuid.PcdProductUrl|"https://anbernic.com/"
  gRockchipTokenSpaceGuid.PcdDeviceTreeName|"rk3576-anbernic-rg-vita-pro"
  gRockchipTokenSpaceGuid.PcdDwc3BaseAddresses|{ UINT32(0x23000000) }
  # The first entry for each bus determines its runtime mapping. I2C1 (the
  # RK806 at 0x23) is mapped for runtime as on the TaishanPi 3M, so that
  # Rk806I2cPowerOffDxe can set DEV_OFF when an OS shuts down through
  # ResetSystem.
  gRockchipTokenSpaceGuid.PcdI2cSlaveAddresses|{ 0x23, 0x51, 0x4e, 0x3b }
  gRockchipTokenSpaceGuid.PcdI2cSlaveBuses|{ 1, 6, 6, 6 }
  gRockchipTokenSpaceGuid.PcdI2cSlaveBusesRuntimeSupport|{ TRUE, TRUE, TRUE, TRUE }
  # Hardware spinlock 6 of 64 (HWSPINLOCK_BASE in Soc.h), shared with
  # AcpiTables/Clock.asl.
  gRockchipTokenSpaceGuid.PcdI2cRuntimeHwLockAddress|0x2AB00018
  gRockchipTokenSpaceGuid.PcdI2cRuntimeHwLockBus|6
  gRockchipTokenSpaceGuid.PcdRtc8563Bus|6
  # The HYM8563 is soldered on (BSP rk3576-rg-vita-pro.dts, &i2c6 hym8563@51):
  # keep it even when its registers are not a valid time, so SetTime can
  # repair it.
  gRockchipTokenSpaceGuid.PcdRtc8563Present|TRUE
  # PSCI SYSTEM_OFF only raises PWR_CTRL1, which the RK806 ignores unless
  # told otherwise; see Rk806I2cPowerOffDxe. A Windows shutdown otherwise
  # stops the SoC and leaves the board powered. The Vita's BSP device tree
  # (rk3576-rg-vita-pro.dts, pmic@23) gives the RK806 a "pmic-power-off"
  # pin state that sets PWRCTRL1 to power down (rk806_dvs1_pwrdn), which is
  # what this driver does at ExitBootServices.
  gRK3576TokenSpaceGuid.PcdRk806I2cBase|0x2AC40000
  gRK3576TokenSpaceGuid.PcdRk806I2cAddress|0x23
  gRK3576TokenSpaceGuid.PcdRk806I2cBus|1
  # GPU 702 MHz test (TODO, todo-staging/gpu702, December 4, 2026): report
  # the GPU rail to the Windows GPU driver, and offer "GPU voltage" with
  # 775 mV on by default, as on the ROCK 4D. vdd_gpu_s0 is RK806 dcdc-reg5
  # (BUCK5) under pmic@23 (vendor and mainline Vita Pro DTS, mali-supply).
  # GpuRail.c raises BUCK5 from 750 to 775 mV only if the PMIC reads 0x80
  # 0x6A, BUCK5 reads exactly 0x28, the chip is a plain RK3576 and TSHUT is
  # armed; otherwise it logs why and maliwddm stays at 594 MHz.
  gRK3576TokenSpaceGuid.PcdGpuRailReport|TRUE
  gRK3576TokenSpaceGuid.PcdGpuRail775Supported|TRUE
  gRK3576TokenSpaceGuid.PcdGpuRail775Default|1
  # Restart hang test: an OS restart through ResetSystem power-cycles every
  # rail through the RK806 instead of resetting the SoC alone.
  gRK3576TokenSpaceGuid.PcdRk806RestartOnReset|TRUE
  gRK3576TokenSpaceGuid.PcdAcpiPwrKeySupported|TRUE
  gRK3576TokenSpaceGuid.PcdAcpiPwrKeyDefault|1
  # Off-mode charge screen (ChargeScreenDxe), on by default: a start caused
  # by plugging in a charger shows the battery and charges, and Windows
  # starts only when the power button is held.
  gRK3576TokenSpaceGuid.PcdChargeScreenSupported|TRUE
  gRK3576TokenSpaceGuid.PcdChargeScreenDefault|1
  # Test (December 1, 2026): the panel's pixel clock from VPLL (140.00 MHz)
  # instead of CPLL / 8 (125 MHz, 53.6 Hz), for the strip on the panel.
  # 140 MHz from VPLL sheared the picture with the old init sequence (image
  # A); the user wants 60 Hz, so it stays on for the vendor init sequence test.
  gRK3576TokenSpaceGuid.PcdVop2MipiDclkVpll|TRUE
  # The panel's video port.  VITA_PANEL_VP=1 (scripts/build.sh passes the
  # environment variable on): the panel on VP1 through Esmart1, as Android
  # has it on this handheld, which leaves VP0 to HDMI and DisplayPort.  It
  # needs a Windows display driver that follows the panel's port (Mali
  # 7.11.44 or later).  VP1 is the default since December 4, 2026 (the
  # user's decision once it worked; builds without the variable had
  # silently gone back to VP0). VITA_PANEL_VP=0: VP0, as before.
  # The first VP1 build (December 1, 2026) was blank because VP1 was given
  # Esmart0, which cannot feed it (Vop2Dxe.c Rk3576LayerSelId).
!ifndef VITA_PANEL_VP
  DEFINE VITA_PANEL_VP             = 1
!endif
!if $(VITA_PANEL_VP) == 1
  gRK3576TokenSpaceGuid.PcdVop2MipiPort|1
!else
  gRK3576TokenSpaceGuid.PcdVop2MipiPort|0
!endif
!if $(VITA_CPU_TEST) == CPU1608
  # 0x1A test: the mainline 1608 MHz OPP (A53 750 mV, A72 737.5 mV minimum),
  # at the inherited rails, which read 850 mV on a 1608 MHz boot.
  gRK3576TokenSpaceGuid.PcdCPULClusterClockHz|1608000000
  gRK3576TokenSpaceGuid.PcdCPUBClusterClockHz|1608000000
  gRK3576TokenSpaceGuid.PcdCpuRailLog|TRUE
  gRK3576TokenSpaceGuid.PcdCpuRailBuildTag|1
!elseif $(VITA_CPU_TEST) == CPU1800RAILS
  # Also the build to use with the Windows CPU governor (vitacpufreq,
  # AcpiTables/CpuFreq.asl): the governor may leave either rail as low as
  # 725 mV, and this build raises both before it sets 1800 MHz.
  # 0x1A test: 1800 MHz with BUCK1 (A72) and BUCK3 (A53) raised to 875 mV
  # first: 50 mV over mainline's 825 mV (A53) and 75 mV over 800 mV (A72),
  # under the 950 mV rail maximum.  A rail that cannot be raised keeps its
  # cluster at the boot rate.
  gRK3576TokenSpaceGuid.PcdCPULClusterClockHz|1800000000
  gRK3576TokenSpaceGuid.PcdCPUBClusterClockHz|1800000000
  gRK3576TokenSpaceGuid.PcdCpuRailLog|TRUE
  gRK3576TokenSpaceGuid.PcdCpuRailMinUv|875000
  gRK3576TokenSpaceGuid.PcdCpuRailBuildTag|2
!else
  # Use the 1800 MHz operating point at the board's inherited CPU rail settings.
  gRK3576TokenSpaceGuid.PcdCPULClusterClockHz|1800000000
  gRK3576TokenSpaceGuid.PcdCPUBClusterClockHz|1800000000
!endif
  # Setup "CPU Maximum Frequency" = Max (CpuMaxFreq.c): A72 2208 MHz at 925 mV, A53 2016 MHz at 900 mV,
  # mainline's top OPPs, plain RK3576 only (OTP check). The default since 2026-12-07, so the first-boot question
  # is not asked (CpuMaxFreqAsk.c). Under Windows vitacpufreq then governs up to 1800 MHz, and above it only
  # with VitaControl's "Higher CPU speeds" on; whatever runs without that driver (Windows setup, WinPE, Linux)
  # runs at Max. Not yet run under a long load with the thermal zones watched. The PVTPLL makes the real clock follow the rail: at the 875 mV of
  # CPU1800RAILS the cores measured 2080 MHz (A72) and 1960 MHz (A53) on 2026-12-04 (work/vita/tools/cpuclk).
  gRK3576TokenSpaceGuid.PcdCpuMaxFreqSupported|TRUE
  gRK3576TokenSpaceGuid.PcdCpuMaxFreqDefault|1
  # NPU off by default and its power cut (2026-12-15: nothing on the Vita uses it); in setup.
  # Video decoder (VDPU383) on: passed on the Vita 2026-12-04 (H.265 videos played).
  # No "Board LEDs" option: the three status LEDs need the battery state, so vitabatt drives them.
  gRK3576TokenSpaceGuid.PcdAcpiNpuDefault|0
  gRK3576TokenSpaceGuid.PcdAcpiVdecDefault|1
  # Modern Standby (S0 idle) on by default: sleep and wake passed on the Vita 2026-12-04.
  gRK3576TokenSpaceGuid.PcdAcpiS0LowPowerIdleDefault|1
  # vqmmc is RK806 PLDO5 (vccio_sd_s0): "SD card UHS-I (test)" in setup.
  gRK3576TokenSpaceGuid.PcdSdUhsSupported|TRUE
  # On by default: the variable store lives on the boot card, so every freshly
  # written card starts with no SdUhs variable. With the old default (0) a new
  # card ran at Default Speed (25 MHz, 3.3 V) until UHS-I was turned on in setup.
  gRK3576TokenSpaceGuid.PcdSdUhsDefault|1
  gRK3576TokenSpaceGuid.PcdTsadcEnable|TRUE
  gRK3576TokenSpaceGuid.PcdAnalogAudioPreset|TRUE
  gRK3576TokenSpaceGuid.PcdAcpiSaradcSupported|TRUE
  gRK3576TokenSpaceGuid.PcdAcpiSaradcDefault|1
  gRK3576TokenSpaceGuid.PcdRk3576SaradcClockInit|TRUE
  gRK3576TokenSpaceGuid.PcdComboPhy0Switchable|FALSE
  gRK3576TokenSpaceGuid.PcdComboPhy1Switchable|FALSE
  gRK3576TokenSpaceGuid.PcdComboPhy1ModeDefault|$(COMBO_PHY_MODE_UNCONNECTED)
  gRK3576TokenSpaceGuid.PcdAcpiPcieRequireRootBridge|TRUE
  gRockchipTokenSpaceGuid.PcdDwcSdhciForceHighSpeed|TRUE
  gRockchipTokenSpaceGuid.PcdDwcSdhciNonDllStrbinDelay|0xa
  gRK3576TokenSpaceGuid.PcdUsbCGuardedHandoff|TRUE
  # USB-C DisplayPort: DP Alt
  # Mode through the HUSB311 at ExitBootServices (UsbTypeC.c, UsbPdDpSrc.c).
  gRK3576TokenSpaceGuid.PcdUsbcDpSupported|TRUE
  gRK3576TokenSpaceGuid.PcdUsbcDpDefault|1
  # Fixed on and not in setup (2026-12-08): video decoder, USB-C DisplayPort, USB-C SuperSpeed either way
  # up, power button, SD card UHS-I and ADC keys. The firmware stores 1 for each on every boot.
  gRK3576TokenSpaceGuid.PcdSetupFixedOn|0x7E
  gRK3576TokenSpaceGuid.PcdSetupLeftOut|0x3F
  # "USB-C SuperSpeed either way up (test)" setup option, on by default
  # since 2026-12-07 (five flips in a row and a restart with a stick
  # attached passed on the Vita): BatteryRuntimeDxe brings the USBDP PHY up
  # again under Windows for a device found on the other CC pin.
  gRK3576TokenSpaceGuid.PcdUsbcSsFlipSupported|TRUE
  gRK3576TokenSpaceGuid.PcdUsbcSsFlipDefault|1
!if $(VITA_USB_LATE_ATTACH_TEST) == TRUE
  gRK3576TokenSpaceGuid.PcdUsbCLateAttachTest|TRUE
!endif
  gRK3576TokenSpaceGuid.PcdUsbCDeviceWaitMs|0

  # Boot and store EFI variables on the primary SD.
  # Publish ACPI for Windows alongside the board FDT.
  gRockchipTokenSpaceGuid.PcdFitImageFlashAddress|0x800000
  gRockchipTokenSpaceGuid.PcdRkFvbNvStorageSpiOffset|0x1600000
  gRockchipTokenSpaceGuid.PcdNvStoragePreferSpiFlash|FALSE

  # The serial port is inside the case: errors and warnings only.
  gRockchipTokenSpaceGuid.PcdSerialDebugPrintErrorLevel|0x80000002
  gRK3576TokenSpaceGuid.PcdConfigTableModeDefault|$(CONFIG_TABLE_MODE_ACPI_FDT)
  # Use the built-in panel timing (DISPLAY_MODE_NATIVE, 0x80000000).
  gRK3588TokenSpaceGuid.PcdRotateNativeBootLogo|TRUE
  # Firmware menus at twice the size on the 6" 1080x1920 panel (960x540 logical, 120x28 text).
  gRK3588TokenSpaceGuid.PcdDisplayScaleDefault|2
  gRK3588TokenSpaceGuid.PcdDisplayModePresetDefault|{ 0x00, 0x00, 0x00, 0x80 }
!if $(RK_DW_HDMI_QP_ENABLE) == TRUE
  # HDMI audio: at ExitBootServices, mclk_sai6 = 12.288 MHz and, with an
  # HDMI sink that declares basic audio, the controller's 48 kHz 2-channel
  # path (DwHdmiQpAudio.c). The DSDT then describes SAI6 and DMA2 for the
  # woa-rk3576 "hdmi" audio endpoint (Sai.asl). The mclk is set on DSI
  # boots too, so the endpoint exists when Windows later drives HDMI itself.
  gRK3588TokenSpaceGuid.PcdHdmiAudioPreset|TRUE
!if $(VITA_DP_AUDIO_TEST) == TRUE
  # DisplayPort audio: the HDMI preset's 12.288 MHz also clocks
  # spdif_tx3, the DisplayPort controller's audio input, and the DSDT
  # describes it for the woa-rk3576 "dp" audio endpoint (Spdif.asl), which
  # is there only on a boot that entered DisplayPort Alt Mode ("USB-C
  # DisplayPort" in setup). Needs pl330dma 1.0.0.15, rk3xi2sbus 1.0.0.15,
  # csaudiork3x 1.0.1.5 and Mali 2758. Not run on hardware.
  gRK3588TokenSpaceGuid.PcdDpAudioPreset|TRUE
!endif
  # Keep the built-in panel available when HDMI has no live hot-plug signal.
  gRK3588TokenSpaceGuid.PcdHdmiRequireLiveHpd|TRUE
  # The default output priority too: the built-in panel first, so that it is
  # Windows' screen also when a monitor is on HDMI at start.  The Mali driver
  # adds HDMI and DisplayPort next to it; an HDMI start leaves the panel dark.
  gRK3588TokenSpaceGuid.PcdDisplayConnectors|{CODE({
    VOP_OUTPUT_IF_MIPI0, VOP_OUTPUT_IF_HDMI0
  })}
!else
  gRK3588TokenSpaceGuid.PcdDisplayConnectors|{CODE({
    VOP_OUTPUT_IF_MIPI0
  })}
!endif

[Components.common]
  Platform/Anbernic/Drivers/LogoDxe/LogoDxe.inf
  $(PLATFORM_DIRECTORY)/DeviceTree/Mainline.inf
  $(PLATFORM_DIRECTORY)/Drivers/ButtonsDxe/ButtonsDxe.inf
  $(PLATFORM_DIRECTORY)/AcpiTables/AcpiTables.inf
  Silicon/Rockchip/RK3576/Drivers/RK3576AcpiPlatformDxe/RK3576AcpiPlatformDxe.inf
  $(PLATFORM_DIRECTORY)/Drivers/BatteryRuntimeDxe/BatteryRuntimeDxe.inf
  $(PLATFORM_DIRECTORY)/Drivers/ChargeScreenDxe/ChargeScreenDxe.inf
  Silicon/Rockchip/RK3576/Drivers/Rk806I2cPowerOffDxe/Rk806I2cPowerOffDxe.inf
  $(PLATFORM_DIRECTORY)/Applications/BluetoothProbe/BluetoothProbe.inf
  $(PLATFORM_DIRECTORY)/Applications/CpuProbe/CpuProbe.inf
  $(PLATFORM_DIRECTORY)/Applications/MemTest/MemTest.inf
