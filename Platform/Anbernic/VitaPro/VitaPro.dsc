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
!ifndef RK_DW_HDMI_QP_ENABLE
  DEFINE RK_DW_HDMI_QP_ENABLE      = FALSE
!endif
  DEFINE RK_DISPLAY_ENABLE         = TRUE
  DEFINE RK_DW_MIPI_DSI2_ENABLE    = TRUE
!ifndef VITA_USB_LATE_ATTACH_TEST
  DEFINE VITA_USB_LATE_ATTACH_TEST = TRUE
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
  gRockchipTokenSpaceGuid.PcdRtc8563Bus|6
  # PSCI SYSTEM_OFF only raises PWR_CTRL1, which the RK806 ignores unless
  # told otherwise; see Rk806I2cPowerOffDxe. A Windows shutdown otherwise
  # stops the SoC and leaves the board powered. The Vita's BSP device tree
  # (rk3576-rg-vita-pro.dts, pmic@23) gives the RK806 a "pmic-power-off"
  # pin state that sets PWRCTRL1 to power down (rk806_dvs1_pwrdn), which is
  # what this driver does at ExitBootServices.
  gRK3576TokenSpaceGuid.PcdRk806I2cBase|0x2AC40000
  gRK3576TokenSpaceGuid.PcdRk806I2cAddress|0x23
  gRK3576TokenSpaceGuid.PcdRk806I2cBus|1
  gRK3576TokenSpaceGuid.PcdAcpiPwrKeySupported|TRUE
  gRK3576TokenSpaceGuid.PcdAcpiPwrKeyDefault|1
  # Use the 1800 MHz operating point at the board's inherited CPU rail settings.
  gRK3576TokenSpaceGuid.PcdCPULClusterClockHz|1800000000
  gRK3576TokenSpaceGuid.PcdCPUBClusterClockHz|1800000000
  gRK3576TokenSpaceGuid.PcdAcpiNpuDefault|0
  gRK3576TokenSpaceGuid.PcdAcpiVdecDefault|0
  gRK3576TokenSpaceGuid.PcdAcpiLedsSupported|TRUE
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
!if $(VITA_USB_LATE_ATTACH_TEST) == TRUE
  gRK3576TokenSpaceGuid.PcdUsbCLateAttachTest|TRUE
!endif
  gRK3576TokenSpaceGuid.PcdUsbCDeviceWaitMs|0

  # Boot and store EFI variables on the primary SD.
  # Publish ACPI for Windows alongside the board FDT.
  gRockchipTokenSpaceGuid.PcdFitImageFlashAddress|0x800000
  gRockchipTokenSpaceGuid.PcdRkFvbNvStorageSpiOffset|0x1600000
  gRockchipTokenSpaceGuid.PcdNvStoragePreferSpiFlash|FALSE
  gRK3576TokenSpaceGuid.PcdConfigTableModeDefault|$(CONFIG_TABLE_MODE_ACPI_FDT)
  # Use the built-in panel timing (DISPLAY_MODE_NATIVE, 0x80000000).
  gRK3588TokenSpaceGuid.PcdRotateNativeBootLogo|TRUE
  gRK3588TokenSpaceGuid.PcdDisplayModePresetDefault|{ 0x00, 0x00, 0x00, 0x80 }
!if $(RK_DW_HDMI_QP_ENABLE) == TRUE
  # Keep the built-in panel available when HDMI has no live hot-plug signal.
  gRK3588TokenSpaceGuid.PcdHdmiRequireLiveHpd|TRUE
  gRK3588TokenSpaceGuid.PcdDisplayConnectors|{CODE({
    VOP_OUTPUT_IF_HDMI0, VOP_OUTPUT_IF_MIPI0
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
  Silicon/Rockchip/RK3576/Drivers/Rk806I2cPowerOffDxe/Rk806I2cPowerOffDxe.inf
  $(PLATFORM_DIRECTORY)/Applications/BluetoothProbe/BluetoothProbe.inf
  $(PLATFORM_DIRECTORY)/Applications/CpuProbe/CpuProbe.inf
  $(PLATFORM_DIRECTORY)/Applications/MemTest/MemTest.inf
