# 板子功能

[English](BOARD-FEATURES.md) | 简体中文

RG Vita Pro 的固件构建里包含什么，由 `scripts/gen-docs` 根据构建写出的 `features.json`
（见 [features-json](dev/features-json.md)）生成；本页和代码不一致时 CI 会失败。这里说的是构建了什么，
不是跑过什么：板上结果见[板子页面](boards/vitapro.md)。

"有，X" 给出默认值；设置项那几行给出默认值，板子始终开启时写"常开"，构建里不提供该选项时写"隐藏"。

<!-- generated:feature-matrix -->

| 功能 | RG Vita Pro |
|---|---|
| Windows（ACPI 表） | 有 |
| Windows 显卡驱动开关 | 有，开 |
| Armbian (U-Boot) 一次启动 | 无 |
| HDMI 输出 | 有 |
| MIPI DSI 屏 | 有 |
| USB-C DisplayPort | 有，开 |
| CPU 空闲状态 | 有，关 |
| 风扇控制 | 无 |
| 网络启动（PXE） | 无 |
| HTTP 启动 | 无 |
| 安全启动 | 有 |
| CPU 最高频率 (`PcdCpuMaxFreqSupported`) | 最高（2208 / 2016 MHz） |
| GPU 电压 (`PcdGpuRail775Supported`) | 775 mV（702 MHz） |
| 风扇模式 (`PcdAcpiFanControlSupported`) | 隐藏 |
| NPU（实验性） (`AcpiNpuSupported`) | 禁用 * |
| USB-C DisplayPort（实验性） (`PcdUsbcDpSupported`) | 常开 |
| USB-C 正反插均为 SuperSpeed（测试） (`PcdUsbcSsFlipSupported`) | 常开 |
| SDIO Wi-Fi（实验性） (`PcdAcpiSdioWifiSupported`) | 隐藏 |
| 40针 UART（实验性） (`PcdPin40Supported`) | 隐藏 |
| 40针 GPIO/I2C/SPI 供应用使用 (`PcdPin40Supported`) | 隐藏 |
| 电源键（实验性） (`PcdAcpiPwrKeySupported`) | 常开 |
| 板载指示灯（实验性） (`PcdAcpiLedsSupported`) | 隐藏 |
| 充电界面 (`PcdChargeScreenSupported`) | 启用 |
| SD 卡 UHS-I（测试） (`PcdSdUhsSupported`) | 常开 |
| ADC 按键（实验性） (`PcdAcpiSaradcSupported`) | 常开 |
| 视频编码器（实验性） (`PcdAcpiVencSupported`) | 隐藏 |
| USB-C 接口驱动（实验性） (`PcdAcpiUsbcPortSupported`) | 隐藏 |

\* 只有 RK3576Dxe 在启动时设置了这个变量才显示（启动时探测，不是构建设置）

<!-- /generated -->

更多：

- 每个设置项、它的变量和各板子的默认值：[设置项参考](settings.zh-CN.md)；
- 各板子的 ACPI 设备以及由什么决定：[ACPI](dev/acpi.zh-CN.md)；
- Windows 驱动：[woa-rockchip](https://github.com/gahingwoo/woa-rockchip)。
