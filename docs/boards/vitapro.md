# Anbernic RG Vita Pro

## Build

On x86-64 Linux. `./build.sh vita --from-source` of
[windows-on-rk35xx](https://github.com/notime2d8/windows-on-rk35xx) does all of
this.

1. Install U-Boot's build tools: bison, flex, bc, swig, Python setuptools and
   pyelftools.
2. Link Linux
   [9437ee8b6cf6](https://github.com/torvalds/linux/tree/9437ee8b6cf607e883b36e44bd755968daaebd48)'s
   device tree includes as in [Building](../dev/building.md).
3. Run the four commands of the [README](../../README.md#build). The result is
   `out/VitaPro/VitaPro-sdcard.img`.

## Write it to a spare card

This erases the partition table. `sdX` is the whole card.

```bash
sudo dd if=out/VitaPro/VitaPro-sdcard.img of=/dev/sdX bs=4M conv=fsync status=progress
```

Put the card into the first slot. Menu opens the setup during the countdown.

If the screen stays dark, look at the light: red is the first loader, amber the
firmware being loaded, green UEFI running. Serial console: UART0, 1500000 baud.

Partitions must start at sector 65536 or later. Linux is untested.
