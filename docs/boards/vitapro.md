# Anbernic RG Vita Pro

`vitapro` loads the firmware from the primary microSD slot (TF1). It
publishes the Anbernic device tree for Linux and ACPI tables for Windows.
Firmware provides the TD4310 display, serial console, TF1 boot and GPIO
menu input. Onboard eMMC is disabled in UEFI, ACPI and the bundled Linux
device tree. The firmware image contains no operating system.

Hardware testing from TF1 reached the UEFI shell and setup with the
built-in panel running at its native 1080×1920 mode. The D-pad, A, and B
worked in setup. Linux boot remains unverified.

The D-pad sends arrow keys, A sends Enter, B sends Esc, and Menu opens
UEFI setup during the boot countdown. The serial console is UART0 at
1500000 baud, 8N1.

## About this port

This is an **unofficial, test-quality** port of
[edk2-rk3576](https://github.com/gahingwoo/edk2-rk3576) to the Anbernic RG
Vita Pro handheld (Rockchip RK3576), kept on branch `rg-vita-pro` of a fork.
Anbernic and the upstream project do not support it. It is test firmware run
from a microSD card: use it at your own risk.

Firmware support includes the MIPI DSI panel (TD4310) and HDMI, battery and
charger (CW2217, SGM41542) with a charge limit, a USB-C port manager with a
USB Power Delivery sink, host role and optional DisplayPort Alt Mode, SD
UHS-I on TF1 and TF2, RK806 power-off and restart, RTL8852BE Wi-Fi power
sequencing, Bluetooth on UART6, HDMI audio, rumble and an off-mode charge
screen. Windows on the handheld needs the Vita Pro drivers, which live in
the separate woa-rk3576 and wddm-mali-g52 forks, not in this repository.
Tested results and open work: [porting notes](../../Porting.md).

The test build used during bring-up:

```bash
git submodule update --init --recursive
scripts/setup-host.sh
scripts/build-spl.sh vitapro
VITA_PANEL_VP=1 VITA_CPU_TEST=CPU1800RAILS scripts/build.sh vitapro hdmi-nldo3-test
scripts/package.sh vitapro
```

All credit for the RK3576 EDK2 port goes to Ga Hing Woo (gahingwoo) and the
edk2-rk3576 contributors; this port only adds the RG Vita Pro board on top.
The firmware is BSD-2-Clause-Patent; imported code keeps its own terms.

## Build

Set up the host and the Linux device-tree include mirror as described in
[Building](../dev/building.md). The Vita Pro DTS and include mirror were
verified together at Linux commit
[9437ee8b6cf6](https://github.com/torvalds/linux/tree/9437ee8b6cf607e883b36e44bd755968daaebd48).
Build the SPL on an x86-64 Linux host with U-Boot's build dependencies
including bison, flex, bc and Python setuptools.

```bash
scripts/build-spl.sh vitapro
scripts/build.sh vitapro
scripts/package.sh vitapro
```

The SPL uses the generic RK3576 U-Boot configuration, DDR firmware v1.09
and Rockchip's SD boost stage. These follow the
[Armbian RG Vita Pro configuration](https://github.com/armbian/build/blob/main/config/boards/anbernic-rg-vita-pro.conf).
The two scripts package the boosted loader at sector 64 and the UEFI FIT
at sector 16384. UEFI variables are stored in the FIT on the card.

## Boot from a spare microSD

Write the raw image at offset zero on a spare microSD card. This overwrites
the first 32 MiB, including the card's current partition table. Replace
`/dev/sdX` with the whole, unmounted device for the spare card.

```bash
sudo dd if=out/VitaPro/VitaPro-sdcard.img of=/dev/sdX bs=4M conv=fsync status=progress
```

Power the Vita Pro fully off, put the card in the primary slot (TF1), and
turn it on. For the first test, look for the UEFI setup screen after the
boot countdown and check D-pad and A/B input.

The status LED is red when SPL starts, amber when it has loaded the FIT,
and green once the EDK2 platform driver runs. If the display stays blank,
note the last LED color and capture UART0 from power-on.

For Linux, create the card's MBR partition table and keep the first 32 MiB
reserved for firmware. Put the EFI loader at `EFI/BOOT/BOOTAA64.EFI` on a
FAT partition starting at or after sector 65536. Use an AArch64 kernel
with the Vita Pro board and panel drivers. Linux can use the firmware's
embedded device tree or a matching tree supplied by its EFI loader.


## Windows bring-up

The Windows test uses ARM64 WinPE build 22621 and the RK3576 storage
drivers from [woa-rk3576 0.5.0](https://github.com/gahingwoo/woa-rk3576/releases/tag/0.5.0).
The Vita Pro's ACPI tables expose the primary microSD controller as
`RKCPFE2C`, which matches the `dwcmshc` driver. The Windows boot test uses
the UEFI framebuffer in the panel's native portrait orientation. Keep
CPU idle states and Secure Boot disabled for this test.

Firmware builds with GPU ACPI include the Mali-G52 and the PWM1 channel 3
backlight resource. The Windows Mali driver can offer landscape rotation
once installed. The UEFI menus already apply the panel's 270-degree mounting
rotation.

Hardware testing booted installed Windows 11 Home from TF1 and reached its
first-boot Preparing screen. WinPE also booted from TF1. WinPE
started `dwcmshc` for `ACPI\RKCPFE2C`, enumerated the spare microSD as
Disk 0, and saved its report to the card. The upstream collector pauses
for a key during its card hotplug experiment. Disk numbering can change
when Windows enumerates the additional storage devices.

The WinPE media puts its FAT volume at sector 65536, past the firmware.
If Windows PE recognizes the microSD, its collector writes disk and
driver enumeration to the card under `woa-debug/out`. The unattended installer applies Windows to the same microSD and creates a
separate EFI system partition for the installed OS.

### Hardware and matching drivers

The following integrations compile for Vita Pro and await testing on the
handheld. The Windows drivers come from the
[RK3576 ARM64 driver bundle](https://github.com/gahingwoo/woa-rk3576/releases/tag/0.5.0).

| Hardware | Firmware and Windows support |
|---|---|
| TF2 | The second DW MSHC and native card detect, exposed to `dwcmshc` at 3.3 V with high-speed SD. |
| Onboard eMMC | Disabled. The board's SDHCI pin setup and ACPI description are in the source. The Windows driver is set aside under `optional\emmc` in the prepared ZIP. |
| RTC and thermal | The HYM8563 on I²C6 serves UEFI GetTime and SetTime. ACPI thermal zones use the RK3576 TSADC. |
| PCIe Wi-Fi | Firmware sequences the radio supply, enable and reset. An experimental ARM64 `rtw89-win` build targets the Windows 11 23H2 image and still needs Vita Pro hardware validation. |
| Headphone audio | ES8388 on I²C3 with SAI1, PL330 DMA, jack detection and the headphone amplifier enable. Uses `rk3xgpio`, `rk3xi2c`, `pl330dma`, `rk3xi2sbus`, `es8323` and `csaudiork3x`. |
| Volume, HOME and PLAY buttons | GPIO volume buttons use Windows Hidinterrupt with `rk3xgpio`. The **ADC keys (experimental)** option exposes the ADC. A patched `rk3xsaradc` adds HOME on channel 1 alongside PLAY on channel 3. |
| Gamepad | SPI1 feeds both analog sticks and GPIO3 carries the digital controls. The Windows HID gamepad source and required SPI patch are available for an ARM64 WDK build. |
| Accelerometer and gyroscope | I²C2 exposes the ICM-42607-P. One ARM64 driver publishes both Windows HID sensors. Windows auto-rotation still needs verification. |
| Board LEDs | The **Board LEDs** option lets `rkled` control the three LEDs. Green is the power indicator. |
| Video decoding | Enable **Video Decoder** and stage the `vdpu383` driver. |
| NPU | Enable **NPU (experimental)** under **ACPI / Device Tree**. Firmware powers both cores through RK806 BUCK2 and exposes `ACPI\RKCP3576` to `rknpu`. The option defaults to off pending Vita Pro hardware testing. |

The prepared `VitaPro-Windows-ARM64-drivers.zip` contains the selected
test-signed drivers and their original certificates. The upstream bundle
has no Vita Pro board profile, so use the individual INF packages. Follow
the upstream instructions for test signing and trusting the included test
certificates. Service storage drivers offline in WinPE. For example, if
`W:\Windows` is the offline installation on TF1 and `D:` holds the
extracted Vita Pro driver bundle, run the following command.

```bat
dism /Image:W:\ /Add-Driver /Driver:D:\drivers /Recurse
```

Keep the bundled Vita Pro device tree when booting Linux from SD. A
separately supplied device tree can enable eMMC independently of UEFI.

For NPU only on an already installed test-signed Windows system, trust
`certs\woa-rk3576-npu.cer` and stage the driver from an administrator
prompt. Reboot with the firmware NPU option enabled.

```bat
pnputil /add-driver drivers\rknpu\rknpu.inf
```

Verify that Device Manager lists the RK3576 NPU under **Neural
processors**, then run the upstream test utility to exercise both cores.
See the [NPU driver project](https://github.com/gahingwoo/woa-rk3576-npu)
and [Windows driver installation guide](https://github.com/gahingwoo/woa-rk3576/blob/main/docs/drivers.md).

The full hardware and rotation SD image stages the experimental
touchscreen, stereo speaker, gamepad, ADC key, motion sensor, battery,
and Wi-Fi drivers during its first boot. It also stages the NPU and
video decoder packages for use with their firmware setup options.
The staged packages and test certificates are available in
`C:\VitaTools` after installation. The image awaits handheld validation.
Vita Pro Windows hardware driver build instructions

### External HDMI firmware test

`scripts/build.sh vitapro hdmi` builds firmware that prioritizes HDMI0
when a monitor is detected and retains MIPI DSI as a fallback. Package it
with `scripts/package.sh vitapro`. The default `scripts/build.sh vitapro`
build uses the internal panel. The test build borrows the RK3576 HDMI clock
and reset sequence from CM5-IO. ROCK 4D's HDMI 5 V GPIO is carrier-specific.
This is an external GOP test. Windows HDMI hot-plug, dual displays, and
HDMI audio still need driver work.

### Open Windows hardware work

- **Wi-Fi.** The RTL8852BE endpoint is expected to report
  `PCI\VEN_10EC&DEV_B852`, the PCI ID targeted by `rtw89-win`. Upstream
  tested on ROCK 5T with Windows 11 24H2. The Vita Pro patch retargets
  WiFiCx and NetAdapterCx for 23H2. Firmware describes the legacy PCIe
  interrupt route in ACPI. Driver start, interrupts, DMA, scanning, and
  connection still need testing on the handheld.
  Vita Pro driver build instructions
  [rtw89-win](https://github.com/Meari-Prototype/rtw89-win/blob/main/README.en.md)
  [Upstream porting guide](https://github.com/Meari-Prototype/rtw89-win/blob/main/docs/en/porting.md)
  [WiFiCx version compatibility](https://learn.microsoft.com/en-us/windows-hardware/drivers/netcx/building-a-wificx-driver-for-multiple-versions-of-windows)
- **Bluetooth.** The Vita Pro board definition uses Realtek H5 on UART6.
  The Windows 11 ARM64 installation image includes the Windows Bluetooth
  stack and SerCx2. The Realtek UART packages checked in Microsoft Update
  Catalog target other architectures or radio IDs. Use the
  [Bluetooth probe](#bluetooth-probe) to record the radio's HCI revision
  and LMP subversion before selecting a transport and firmware pair.
- **Battery and charging.** The Windows battery driver reads live charge
  level, voltage, and charger state through a read-only UEFI runtime
  query. I²C6 stays under firmware control in Windows and uses the same
  transaction lock for telemetry and the HYM8563 RTC. The driver package
  and a PowerShell readout both await validation on the handheld.
  Vita Pro battery installation and testing
- **USB-C.** The `VitaUsbCPower` Windows startup service polls the HUSB311
  and refreshes the SGM41542 watchdog through UEFI runtime services.
  Windows' inbox xHCI driver handles data. This combination kept USB input
  working through Windows Setup on the Vita Pro.

The RK3576 Windows tree already ports the relevant WoR GPIO and I²C
drivers and adds SPI and SARADC support. The RK3588 firmware and Windows
driver projects provide comparison points for HDMI GOP and USB host
bring-up. The separately staged RK3576 NPU package remains the match for
`ACPI\RKCP3576`.
[EDK2 RK3588](https://github.com/edk2-porting/edk2-rk3588)
[WoR Rockchip Windows Drivers](https://github.com/worproject/Rockchip-Windows-Drivers)
[RK3576 NPU](https://github.com/gahingwoo/woa-rk3576-npu)

### USB-C keyboard test

Connect a wired keyboard through a passive USB-C to USB-A host adapter
before turning the Vita Pro on. Test the keyboard in the UEFI menu and
again as soon as Windows Setup loads. Repeat from a cold boot with the
USB-C plug flipped. Leave the adapter attached until shutdown and use a
fully charged battery.

UEFI waits for the HUSB311 to initialize and for the cable detection
signals to stabilize. It checks VBUS at both the HUSB311 and SGM41542
before enabling the 5 V boost. If a cable is attached at power-on, UEFI
sets the SuperSpeed lane mapping and waits for PHY lock before starting
the host controller. If host power is unavailable during DXE, UEFI
retries at ReadyToBoot and can bring up the PHY at handoff.

The serial log reports `5 V host power on CC1` or `5 V host power on CC2`
and the SuperSpeed PHY lock. Windows' built-in xHCI driver sees the ACPI
host controller once firmware confirms the PHY and cable state.
In Windows, `VitaUsbCPower` logs port state and the watchdog refresh count
to `%SystemRoot%\VitaUsbCPower.log`. Leave the keyboard attached for five
minutes to test beyond the 160-second watchdog timeout. Then unplug it,
wait several seconds, and reconnect in the same plug orientation. Repeat
with a cold boot in the other orientation. Disconnect any existing host
adapter before testing a known 5 V charger.

The recovery test firmware rechecks an adapter after confirmed watchdog
expiry. A boost fault requires a physical disconnect before sourcing can
resume. Boot with the host adapter attached so firmware can configure the
PHY. Starting with an empty port and switching SuperSpeed lanes live
still require hardware verification.

The upright SD image rotates the boot logo in the native framebuffer
and publishes its position and orientation through ACPI BGRT. WinPE
and Windows Setup request the panel's upright landscape mode after
loading the Mali-G52 driver.
Landscape setup test image

### Windows power button

Enable **Power button (experimental)** in the UEFI **ACPI / Device Tree**
menu. The firmware exposes `ACPI\RKCP806B` and configures GPIO0_A6 as the
RK806 interrupt input. The Windows ARM64 `rk806pwrkey` driver needs the
Rockchip I²C and GPIO drivers. It exposes the short press as a HID power
button, whose action is set under Windows Power Options. This path needs
Vita Pro hardware testing, including whether the board fully powers off
at the end of a Windows shutdown.

### Bluetooth probe

Flash `VitaPro-Bluetooth-Probe-sdcard.img` to a spare microSD and boot the
Vita Pro. Alternatively, copy `VitaBluetoothProbe.efi` to a FAT volume on
the existing SD and run it from the UEFI shell. The probe uses UART6 M1
at 115200 baud with even parity. It powers the radio using the mainline
board's GPIO assignments, negotiates H5, and requests HCI Read Local
Version Information. It powers the radio down after displaying the HCI
revision, LMP subversion, and manufacturer ID. If it times out, record
the failed phase, UART receive count, and line errors shown on screen.

The probe runs without downloading firmware. Windows pairing still
requires a compatible H5 transport driver and the radio's firmware.
[Vita Pro device tree](https://lists.infradead.org/pipermail/linux-rockchip/2026-July/074097.html)
[Microsoft Bluetooth UART driver model](https://learn.microsoft.com/en-us/windows-hardware/design/component-guidelines/bluetooth)
