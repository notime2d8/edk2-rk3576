# SPDX-License-Identifier: BSD-2-Clause-Patent

  INF Platform/Anbernic/Drivers/LogoDxe/LogoDxe.inf
  INF RuleOverride = DTB $(PLATFORM_DIRECTORY)/DeviceTree/Mainline.inf
  INF $(PLATFORM_DIRECTORY)/Drivers/ButtonsDxe/ButtonsDxe.inf
  INF RuleOverride = ACPITABLE $(PLATFORM_DIRECTORY)/AcpiTables/AcpiTables.inf
  INF Silicon/Rockchip/RK3576/Drivers/RK3576AcpiPlatformDxe/RK3576AcpiPlatformDxe.inf
  INF $(PLATFORM_DIRECTORY)/Drivers/BatteryRuntimeDxe/BatteryRuntimeDxe.inf
  INF $(PLATFORM_DIRECTORY)/Drivers/ChargeScreenDxe/ChargeScreenDxe.inf
  INF Silicon/Rockchip/RK3576/Drivers/Rk806I2cPowerOffDxe/Rk806I2cPowerOffDxe.inf
