# UEFI firmware for the Anbernic RG Vita Pro

EDK2 for the RG Vita Pro (RK3576), so it starts Windows 11 23H2 ARM64 like a
PC. A fork of [gahingwoo/edk2-rk3576](https://github.com/gahingwoo/edk2-rk3576).

> Unofficial, test quality. It runs from a microSD card and leaves the
> handheld's own storage alone.

**To install Windows, use
[windows-on-rk35xx](https://github.com/notime2d8/windows-on-rk35xx).**

## What it does

- Upright screen and boot logo, HDMI, D-pad and buttons in the setup menu.
- Battery and charging, also under Windows; a charge screen when switched off.
- USB-C: charging at 9 V, USB host, DisplayPort.
- Both microSD slots at UHS-I speed.
- ACPI for every part Windows uses: controls, touch, sensors, sound, Wi-Fi,
  Bluetooth, NPU, video decoder, temperatures, CPU and GPU speed.

## Build

```bash
scripts/setup-host.sh
scripts/build-spl.sh vitapro
scripts/build.sh vitapro
scripts/package.sh vitapro
```

Writing it to a card and more: [docs/boards/vitapro.md](docs/boards/vitapro.md).

## Thanks and licence

The RK3576 port is by [gahingwoo](https://github.com/gahingwoo) and the
edk2-rk3576 contributors. Hardware references: the vendor's Android kernel and
Armbian. BSD-2-Clause-Patent ([LICENSE](LICENSE)); imported code keeps its own
terms.
