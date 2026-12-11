# edk2-rk3576 for the Anbernic RG Vita Pro

UEFI firmware (EDK2 / TianoCore) for the Anbernic RG Vita Pro handheld
(Rockchip RK3576), so it boots Windows 11 23H2 ARM64 and Linux like a PC.
This is the `rg-vita-pro` branch of a fork of
[gahingwoo/edk2-rk3576](https://github.com/gahingwoo/edk2-rk3576), whose
`main` (the CM5-IO, ROCK 4D and TaishanPi 3M) it follows.

> **Unofficial, test quality.** Anbernic and the upstream project do not
> support this port. The firmware runs from a microSD card and leaves the
> handheld's own storage alone; use it at your own risk.

```
BootROM -> U-Boot SPL -> TF-A BL31 -> EDK2 (BL33) -> OS
```

A working Vita Pro under Windows needs four parts:

| Part | Where |
| --- | --- |
| This firmware | this branch |
| Windows drivers: input, sound, storage, power, sensors, VitaControl | [notime2d8/woa-rk3576](https://github.com/notime2d8/woa-rk3576/tree/rg-vita-pro) |
| Mali-G52 display and graphics driver | [notime2d8/wddm-mali-g52](https://github.com/notime2d8/wddm-mali-g52/tree/rg-vita-pro) |
| RTL8852BE Wi-Fi driver | [notime2d8/rtw89-win](https://github.com/notime2d8/rtw89-win/tree/rg-vita-pro) |

## What the firmware does

**Screen and boot.** The TD4310 MIPI DSI panel (portrait 1080x1920) with
menus, the boot logo and Windows' boot text turned upright and a Large
firmware text size; HDMI. The D-pad and buttons work in the firmware (A =
Enter, B = Esc, Menu opens setup). The status LEDs show boot progress: red
at SPL, amber once the firmware image is loaded, green when EDK2 runs.

**Battery and charging.** The fuel gauge (CW2217) and charger (SGM41542)
belong to the firmware, also under Windows, which reads them through
runtime variables: battery level, power, temperature, a charge limit,
charging current chosen by battery temperature. When a charger switches
the handheld on, an off-mode charge screen shows the battery; hold the
power button to start the OS.

**USB-C.** A USB Power Delivery sink (9 V 2 A), USB host with hubs and
plug-in after boot in either orientation, DisplayPort Alt Mode to a screen
or dock, and a clean power-off with a device attached.

**Storage.** Both microSD slots at UHS-I SDR104 (1.8 V switched through
the RK806 PMIC for TF1 and a GPIO for TF2); failed block transfers are
recovered instead of losing the boot volume.

**Devices for the OS.** ACPI descriptions for the gamepad (sticks over
SPI, rumble motor on PWM), touch controller, motion sensors, HOME/PLAY and
volume keys, speakers (ES8388 with two AW87391 amplifiers), HDMI and
DisplayPort audio, RTL8852BE Wi-Fi (with a PCIe power cycle at boot),
Bluetooth on UART6, RTC, thermal zones, NPU and video decoder.

**Power and clocks.** CPU at 1800 MHz with its rails set first, the GPU
rail for the Windows frequency driver, RK806 power-off at shutdown and
restarts through the PMIC, and a record of why the PMIC started.

**Tools.** VitaMemTest.efi (memory test), CpuProbe and BluetoothProbe.

## Build and flash

On an x86-64 Linux host, as in [Building](docs/dev/building.md):

```bash
git submodule update --init --recursive
scripts/setup-host.sh
scripts/build-spl.sh vitapro
scripts/build.sh vitapro
scripts/package.sh vitapro
```

Write `out/VitaPro/VitaPro-sdcard.img` at offset zero on a microSD card
(this replaces the first 32 MiB and the partition table), put it in TF1
and power on. Board notes, build switches and the Windows bring-up are in
[docs/boards/vitapro.md](docs/boards/vitapro.md).

## Credits and licence

All credit for the RK3576 EDK2 port goes to Ga Hing Woo
([gahingwoo](https://github.com/gahingwoo)) and the edk2-rk3576
contributors; this branch adds the RG Vita Pro board on top. The vendor
Android kernel and Armbian's RG Vita Pro configuration were the hardware
references. The firmware is BSD-2-Clause-Patent ([LICENSE](LICENSE));
imported code keeps its own terms. The upstream README is in
[README.zh-CN.md](README.zh-CN.md) (Chinese) and on
[edk2-rk3576.gahingwoo.com](https://edk2-rk3576.gahingwoo.com/).
