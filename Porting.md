# RG Vita Pro porting notes

Paths written `<work>/...` are test kits kept outside this repository;
`<toolchain>` is the extracted Wine, WDK and iasl tool set.

Status as of November 28, 2026. The test target is Windows 11 23H2 ARM64
booted from TF1. The main test card's working installation was backed up
and the card now holds the Windows 11 Pro deployment image described
below, which has not been booted yet. The spare card has been used for
firmware and clean-setup trials. Driver staging, PnP start, and functional
testing are separate milestones.

## Hardware progress

| Hardware | What we have verified | Work remaining |
| --- | --- | --- |
| TF1 and Windows boot | UEFI, WinPE, Setup, and the installed 23H2 desktop boot from the primary microSD with `dwcmshc`, at High Speed (50 MHz, 3.3 V). | Revalidate from a freshly prepared image whenever boot or storage packages change. Test the UHS-I (SDR104) kit in `<work>/sd-uhs/`. |
| HDMI and Mali-G52 | HDMI reached Windows. With Mali `7.11.32.717` (WDDM 2.0), a desktop trace recorded 38,480 completed GPU jobs and no failed or stalled jobs over 342 seconds. | Test the upstream ci `maliwddm` `1.53.16.146` (`wddm-mali-g52@9d2def3`: vsync at the mode's own rate, batched frees, HDMI 2.0 scrambling) staged by the Pro image. Longer application testing, HDMI hot-plug and audio, and dual displays. Keep Basic Display available for recovery. The [Mali boot guard](Platform/Anbernic/VitaPro/WindowsDrivers/MaliGuard/README.md) automates that fallback but has not run on hardware yet. |
| Internal DSI and rotation | The TD4310 panel worked in UEFI with the internal-panel build. A separate DSI graphics trial reported a 1080×1920 framebuffer and completed GPU jobs. | The main card still had no usable internal output in the HDMI-enabled configuration. Verify fallback with HDMI absent, then rotation in WinPE, the Windows preparing screen, Setup, and the desktop. |
| USB-C host | USB keyboard and mouse worked through Setup using Windows xHCI and `VitaUsbCPower`. A spare-card cold boot with an empty port later detected a CC1 attachment and recorded 13 charger watchdog refreshes. | Validate late attach in the other orientation, repeated hot-plug, hubs, SuperSpeed, and charging transitions. |
| Audio | Playback worked on hardware after installing the ES8388 Driver Store package `1.0.0.12`. The path uses I²C3, SAI1, and PL330 DMA. | The built-in speakers worked. Recheck them on the Pro image, which has upstream I²C, DMA, SAI and WaveRT drivers. Verify the headphone route and jack detection. A start error appeared in the logs despite audible playback. |
| Wi-Fi | The RTL8852BE connected on 23H2 with `rtw89win 0.0.11.4` and `rtw8852b_fw-2.bin` after a targeted restart when affected by Code 10. | Cold-boot test the staged automatic retry, then verify repeat boot, reconnect, and sustained traffic. |
| Battery and RTC | The `vitabatt` driver started and the handheld reported battery status. Firmware owns I²C6 and serializes CW2217 gauge and SGM41542 charger reads with HYM8563 RTC access. | Compare charger status across plug transitions and measure actual charging current. The spare-branch BC1.2 current-limit experiment still needs hardware validation. |
| Power and volume buttons | The WDK-built `rk806pwrkey 1.0.0.11` worked on the handheld and was kept enabled, including the configured short-press action. Volume keys also responded during earlier losses of USB input. | Recheck on the Windows 11 Pro image. |
| Touchscreen | Windows enumerates the Synaptics RMI4 controller. The WDK-built `vitarmi 1.0.0.11` reported a start error (`0xC00000E5`). On the r4 Pro install, `1.0.0.13` started and retried 240 times without failing its start. Every attempt failed at the first page-select write (register `0xFF`) with `0xC0190002`, which is upstream `rk3xi2c`'s I²C NACK status. So the controller at `0x70` never answered: it was unpowered or held in reset on that HDMI boot with the old working firmware. | Test `1.0.0.13` with firmware built from the current tree, whose `PlatformEarlyInit` powers the LCD supply and releases the touch reset on every boot; the CPU rail and `ip1`/`ip2` test images have it. Then check coordinates on the built-in panel. |
| Gamepad, ADC keys, and motion | The rebuilt SPI controller, SARADC, and motion drivers started, and the digital controls worked. On the r4 Pro install, `vitapad 1.0.0.13` with `rk3xspi 1.0.0.12` read the sticks: `VitaPadSpiTransfer` 0, `VitaPadSpiBytes` 128, `VitaPadSpiRead` 0, and the frame holds the MCU's `Z:` reply. The earlier `0xC0000186` is gone. The ADC driver recorded no errors. | Check the sticks in `joy.cpl`. Verify HOME/PLAY, jack sensing, accelerometer, gyro and auto-rotation with `<work>/todo-staging/inputs/Test-VitaInputs.ps1`. |
| Bluetooth | The radio is the RTL8852BS, the Bluetooth core of the RTL8852BE-VS module, on UART6 M1 using H5 at 8E1, per the vendor DTS and kernel. `rtkh5bt` `0.1.0.1` is a KMDF H5 driver ported from Linux `hci_h5`/`btrtl` on woa-rk3576's `bcm4345bt`. It binds the new `ACPI\RKCP8852` and hands off to the in-box BthMini; its host tests pass (25,231 checks). The firmware is Armbian's `rtl8852bs_fw`/`config`, identical to the vendor kernel's. The ACPI patch and package are in `<work>/bluetooth-h5/`. | Apply the ACPI patch and test on the handheld (T0–T9): the ROM version (expected HCI revision 0x000B, LMP 0x8852), pairing and transfers. Voice (SCO) is not supported. Check the firmware licence, whose patent grant covers OSI-licensed systems only, before distributing it. |
| Secondary and optional hardware | TF2 is described in ACPI. NPU, video decoder, and board LED control have experimental firmware options and default to off. Onboard eMMC is intentionally disabled. | Validate TF2 and each optional feature on a spare card with its matching package. Keep eMMC disabled for SD-only testing. |

## Bring-up findings

### Display and boot stability

The HDMI-capable firmware now checks live HDMI hot-plug before choosing
HDMI and falls back to DSI when HDMI is absent. A separate priority fix
reseeds saved output priorities when they are incompatible with the current
build, which matters when switching from HDMI-first to DSI-only firmware.
The combined HDMI/DSI fix passed host checks. The main card failed to boot
during a trial that also changed graphics, power-key, and tracing settings.
It booted again after a rollback. Subsequent isolated trials confirmed
Mali and the RK806 power button using the known bootable firmware.
The earlier boot failure remains unexplained, and the integrated DSI fix
still needs a standalone test on the handheld.

The custom logo, the UEFI framebuffer, WinPE, early Windows boot graphics,
and the Windows desktop each have their own orientation behavior. The
Basic Display rotation helper was put aside for the Mali trial. If testing
it again, query the active display path and rotate only the internal panel
when HDMI is inactive. Check the Windows preparing screen independently,
since it can appear before the helper runs.

Rotation in the Mali driver is ready to test in
`<work>/mali-rotation/`. It holds a four-patch series on
0.5.0 that also applies to upstream 8c9df5b, and a package,
`7.11.33.1`. Findings:
- **No hardware rotation.** The RK3576 VOP2 cannot rotate 90° or 270° on
  any window: its Esmart and Cluster windows only mirror. DWM pre-rotates
  into the native 1080×1920 primary, with a CPU copy as the fallback.
- **Windows picked portrait.** 0.5.0 already offered all four rotations,
  and Windows chose identity, so the panel came up portrait. On a DSI
  boot (BLPR 1), the driver now offers only upright until Windows has
  committed it once, then all four. HDMI is unchanged.
- **Upright is ROTATE90.** On the Vita Pro, upright is WDDM ROTATE90. A
  host test shows it pixel-identical to UEFI's 270° panel rotation and
  `VitaRotate`'s `DMDO_90`.
- **Built under Wine.** `maliwddm` builds with imports identical to 0.5.0's.
  It needs `/GL` with `/LTCG`, `libcntpr` and `armasm64`, plus a stand-in
  for `ctrpp`. The recipe is `tools/build.py` in that folder.
- **Needs live HPD.** The firmware publishes `GPU0.BLPR` only when the
  panel is the GOP's primary output, so test with firmware that selects
  by live hot-plug (the `internal-panel` session's `ip1`/`ip2`).
[Display code](Silicon/Rockchip/RK3576/Drivers/RK3576Dxe/Display.c) ·
[Rotation helper notes](Platform/Anbernic/VitaPro/WindowsDrivers/SetupDisplay/README.md)

### USB power, regulators, and clocks

Windows uses its inbox xHCI driver for transfers. Firmware manages Type-C
attach and orientation through HUSB311 and the USB PHY. The Windows
`VitaUsbCPower` service refreshes the SGM41542 watchdog through the
`VitaProUsbCPort` UEFI runtime interface. Earlier Setup sessions sometimes
lost keyboard and mouse while volume input still worked. With the
firmware and service changes, USB stayed powered through Setup. The Vita Pro
build enables the late-attach handoff by default.

The experimental HDMI regulator build programs RK806 NLDO3 to 837.5 mV.
An earlier UEFI probe reported both CPU clusters at 1608 MHz and the
RK806 BUCK1 and BUCK3 selectors at 850 mV. Those readings describe the
programmed values on that boot. The current board source requests
1800 MHz for both clusters using inherited CPU rail settings. Physical
rail voltage, sustained Windows frequency, and the cause of earlier
restarts remain unverified.
[Vita Pro board configuration](Platform/Anbernic/VitaPro/VitaPro.dsc) ·
[USB service source](Platform/Anbernic/VitaPro/WindowsDrivers/UsbC)

### ACPI and driver binding

- The power-key child `ACPI\RKCP806B` depends on the RK806 I²C1 ACPI parent
  and the GPIO0_A6 interrupt. Adding the parent exposed the device to
  Windows. The earlier package failed to load. The WDK rebuild of the
  upstream power-key driver worked.
  [RK806 power-key source](https://github.com/gahingwoo/woa-rk3576/tree/main/drivers/input/rk806pwrkey)
- The Wi-Fi log recorded an early guard-marker flush timeout before Code 10
  with problem status `0xC00000A3`. A restart of the exact PCI device worked.
  The staged `VitaWiFiRetry` service waits until at least three minutes after
  boot and attempts one restart only when the specific failure and guard
  conditions match. It records results in
  `C:\Windows\VitaWiFiAutoRetry.log`. The automatic path needs a hardware
  boot to confirm it.
  [Wi-Fi retry source](Platform/Anbernic/VitaPro/WindowsDrivers/WiFi/RetryService.c)
- Touch reset is part of the internal-panel preparation path. Check the
  reset pin when HDMI wins and that path is skipped. This is a lead for
  the touchscreen problem. The TaishanPi 3M Goodix driver is a reference for
  SPB and VHF integration. Vita Pro needs its own RMI4 protocol support.
  [Vita Pro touch driver](Platform/Anbernic/VitaPro/WindowsDrivers/Touch) ·
  [TaishanPi 3M reference](docs/boards/tspi3m.md)
- A staged update can leave the old driver bound. This mattered for audio
  and Wi-Fi. Check the active driver version and service binary path on the
  device instance after each update, even when DISM returns success.

## Package and test Windows drivers

1. **Build against the target OS.** Use the ARM64 Release target of the
   Microsoft WDK/MSVC build for drivers with WDK projects. The repository's
   build script pins WDK/SDK `10.0.26100.0` and records MSBuild logs. Pin the
   upstream source revisions and apply the Vita Pro patches before building.
   For the 23H2 Wi-Fi package, retain the WiFiCx 1.0 and NetAdapterCx 2.2
   compatibility settings. Verify the ARM64 PE machine type and dependencies
   against the installed OS. Use the upstream signed package where it already
   matches the target and works on hardware.
   [Vita Pro driver build notes](Platform/Anbernic/VitaPro/WindowsDrivers/README.md) ·
   [WDK build script](Platform/Anbernic/VitaPro/WindowsDrivers/Packaging/Build-WdkDrivers.ps1)
2. **Package by INF.** Keep each INF, SYS, catalog, required firmware or other
   payloads, and its license together. Use DIRID 13 for compatible drivers
   so that the service binary resolves to `%13%\driver.sys`. For a driver
   that loads a companion firmware file, locate it relative to the loaded
   driver package and match the INF source and destination subdirectories.
   Verify the ACPI or PCI hardware ID, dependencies, and the intended
   `DriverVer` date and version.
   [Microsoft Driver Store guidance](https://learn.microsoft.com/en-us/windows-hardware/drivers/develop/run-from-driver-store)
3. **Validate and sign the final package.** Run the WDK INF validation tools
   and generate the catalog after the INF and payload bytes are final. The
   build script uses `Inf2Cat /driver:<package> /os:10_NI_ARM64` for this
   test target. Sign the catalog with SignTool and verify it against the
   final payloads. If a binary needs an embedded signature, sign it before
   generating the catalog. Ship only the public certificate with a
   test-signed package. Use the test trust configuration on the test
   installation and keep the previous signed package for rollback.
   [Microsoft Inf2Cat guidance](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/inf2cat) ·
   [Microsoft test-signing guidance](https://learn.microsoft.com/en-us/windows-hardware/drivers/install/test-signing-driver-packages)
4. **Stage and verify the binding.** In WinPE, use
   `dism /Image:W:\ /Add-Driver /Driver:D:\driver\driver.inf` for an
   offline installation after identifying the actual Windows and package
   volume letters. Include TF1 storage in both WinPE and installed Windows.
   On an existing desktop, use `pnputil /add-driver <path-to-inf> /install`
   for the package under test, then
   `pnputil /enum-devices /instanceid "<instance-id>" /drivers` to inspect
   matches and rank. Check the bound INF, version, and service `ImagePath`.
   Use the specific instance for a restart and confirm the published
   `oemNN.inf` and its version before removing any superseded package.
   Removing a package also deletes the files its INF copied outside the
   Driver Store. Upstream saw this delete `System32\maliumd*.dll` that the
   current Mali package had copied under the same names, leaving Code 43.
   [Microsoft PnPUtil command reference](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/pnputil-command-syntax) ·
   [WDK test installer](Platform/Anbernic/VitaPro/WindowsDrivers/Packaging/Install-WdkTestDrivers.ps1)
5. **Change one component per boot trial.** Back up the known-working FIT,
   UEFI settings, BCD, and test driver package. Keep a way to boot WinPE for
   offline rollback. On an installed Vita Pro SD card, match the SPL and
   FIT layout before updating firmware. Start at the FIT offset and stop
   before the FIT's `nvdata` payload. Verify the written region by reading
   it back and comparing it against the corresponding bytes of the image.
   This preserves the partition table, Windows data, and live UEFI variables.
   Reserve whole-card image writes for fresh deployment cards. Keep the
   firmware and Windows package versions alongside the test notes.
   [Firmware update procedure](docs/flash.md#updating-the-firmware-and-keeping-everything-else) ·
   [Firmware image layout](docs/dev/image-layout.md)
6. **Collect evidence from the run.** Save `setupapi.dev.log`, relevant
   Kernel-PnP and System events, the device problem code and status, and
   driver-specific logs. Record the connection or workload that actually
   passed. A Kernel-Power 41 event with no bugcheck records an unclean
   restart without identifying a driver. Enable verbose boot tracing for
   a focused reproduction and retain the normal boot profile for
   comparison.

## Build Windows drivers on Linux with Wine

Vita Pro kernel drivers build on the Linux host with Microsoft's own ARM64
compiler and linker under Wine, with no Windows PC or CI runner.
- **Toolchain:** MSVC 14.44 Hostx64/arm64 `cl.exe` and `link.exe`, WDK and
  SDK 10.0.26100 (km headers and libraries, KMDF 1.15 to 1.35), and Wine
  10.0 unpacked from Ubuntu packages.
- **Sandbox:** `run.sh` runs Wine in a bwrap sandbox that binds `/`
  read-only and `/tmp` read-write. The prefix is `prefix6`, which has
  wine-mono for Inf2Cat.
- **Build flags:** the WDK's kernel-mode flags (`/kernel`, `/guard:cf`,
  `/GS`, `/Zl`), the KMDF version each project's vcxproj names, and a
  `/driver` link with `/entry:FxDriverEntry` against `wdfdriverentry.lib`.

Microsoft's Inf2Cat runs the Windows 11 23H2 ARM64 signability check
(`/os:10_NI_ARM64`) under Wine and reports INF errors and warnings
normally. It then crashes writing the catalog, and SignTool does not run
under Wine either. Those two steps are done by script instead:
- **Catalog:** the script writes it from a known-good WDK catalog template
  and adds the SHA-256 and SHA-1 member hashes and hardware IDs. PE files
  are hashed without their signature.
- **Signing:** `osslsigncode` signs the driver and the catalog with the
  existing Vita Pro test signer (CN=RG Vita Pro Windows Hardware Test).
- **Checks:** the script checks that the PE is ARM64 with Control Flow
  Guard, verifies the signature chain of the driver and the catalog, and
  confirms the catalog contains each package file's hash and name.

Seven packages built this way passed Inf2Cat on November 27, and
`vitarmi 1.0.0.13` on November 28. Windows still has to confirm that each
one loads and works on the handheld.

The tools live in tmpfs `/tmp`, so they vanish on reboot. A permanent copy
is in `<toolchain>`, outside the repository. After a reboot,
run `restore-to-tmp.sh`. Source `env.sh` before a firmware or image build,
because the host does not have `iasl`, pyelftools (`scripts/package.sh`),
wimlib or 7-Zip installed. The test signer's private key stays out of the
repository and out of every package. Packages ship only its `.cer`.
`<toolchain>/README.md` lists what each directory holds.
[Microsoft Inf2Cat](https://learn.microsoft.com/en-us/windows-hardware/drivers/devtest/inf2cat)

## Windows 11 Pro deployment card

`out/VitaPro/VitaPro-Windows11-23H2-Pro-Upstream-SD.img` was built on
November 28 and written to the main test card with a full read-back. It
has not been booted yet.
- **Windows:** the Windows 11 Pro ARM64 22631.5909 `install.wim` from the
  Pro/Enterprise/Education volume-license ISO. Index 1 is Enterprise and
  index 2 is Pro. Pro was exported on its own, so the deploy script's
  `/Index:1` selects it.
- **WinPE:** unchanged from the earlier images, based on woa-rk3576 0.5.0.
- **Firmware:** the HDMI variant, on edk2-rk3576 `3508631` with the
  edk2-rk3588 SpiLib fix.
[Image builder](Platform/Anbernic/VitaPro/WindowsDrivers/SetupDisplay/BuildProUpstreamImage.py) ·
[Image staging scripts](Platform/Anbernic/VitaPro/WindowsDrivers/SetupDisplay/ProImage)

The previous full images staged the 1.0.0.10 drivers. The main card had
moved past them through WinPE maintenance updates, so the Pro image takes
each package from the newest applied update on the card:
- ES8388 Driver Store `1.0.0.12`
- WDK power key `1.0.0.11`
- `vitapad 1.0.0.13` with `rk3xspi 1.0.0.12`
- battery, accelerometer, ADC keys and Wi-Fi from the WDK update
- the `VitaUsbCPower` and `VitaWiFiRetry` services, registered the same
  way as on the card

Upstream woa-rk3576 ci packages (`f0d40f6`) replace the unpatched
drivers: I²C, PL330 DMA with write-combined microcode and a barrier before
`GO`, SAI, the WaveRT endpoint with a write-combined buffer, LEDs, NPU,
VDPU383 and Mali. The SD boot drivers `dwcmshc` and `rk3xgpio` stay at
0.5.0, because their source has not changed upstream. The image also
installs the Mali boot guard from `SetupComplete.cmd`.

The first deployment applied Windows in 24 minutes and staged the
drivers through `rkled`. WinPE then went down, by crash or reset, and
the last lines of DISM's output never reached the card. The setup
offline log shows `rkled` itself completed. The next WinPE boot refused to
continue, because Windows was already on the partition. That run had
loaded the ci Mali driver into WinPE, where rotation failed (returned 2),
plus `vitarmi 1.0.0.13` and a newer `rk3xi2c` that asked for a reboot.
The earlier Upright deployment had loaded Mali 0.5.0 there without
trouble.

The fix has two parts:
- **WinPE loads nothing new.** Loading Mali, touch or I²C into WinPE is
  now opt-in (`winpe-mali.tag` and `winpe-drivers.tag` at the root of
  WINPE). The deployment doesn't need them.
- **The deployment can resume.** After a complete apply, it writes
  `VitaApplied.tag` on WINPE, and a later WinPE boot resumes with the
  staging. The card was given that tag by hand, because its logs show the
  apply finished with no DISM errors.

Which driver took WinPE down is still open.

The resumed deployment finished, and Windows setup then ran normally
for 8 minutes. The machine went down again partway through the specialize
pass, with no setup error logged. Both failures share one cause the image
introduced. Every firmware the main card ran from the evening of November
27 on was the `hdmi-nldo3-test` variant, which sets RK806 NLDO3 to
837.5 mV. The Pro image used the plain `hdmi` variant of the older Upright
image, which leaves NLDO3 unset. Its saved UEFI settings were otherwise
equivalent to the build defaults. The r3 image used
`scripts/build.sh vitapro hdmi-nldo3-test`, and it failed the same way. WinPE went down after five driver stagings, with no new
drivers loaded in WinPE. Windows setup then went down during device
installation, at 8 of 14 devices.

The card's UEFI variable store recorded the Windows crash. `BugCheckCode`
was `0x1A` (MEMORY_MANAGEMENT) with parameter 1 `0x5100`, which means
Windows found its memory-tracking data corrupted. The dump-progress
steps that follow show it was a real bugcheck, not a power loss. The SPL
and DDR setup were byte-identical to the working card's. The difference
is the UEFI firmware built from the current tree. Typical causes are a
controller left doing DMA after the hand-off, or a wrong memory map.

The r4 image (`VitaPro-Windows11-23H2-Pro-WorkingFW-SD-r4.img`) carries
the last working card's firmware byte for byte, from the November 28
10:04 backup, with everything else as in r3. If r4 installs, the fault
is in the firmware built from the current tree, and bisecting the
working-tree firmware changes is next.

The Windows ISO was not the problem. Setup ran normally until the
machine went down, and WinPE went down before the Pro image ran.

r4 completed Windows setup, but that did not clear the current
firmware. Every boot after setup bugchecked with `0x1A`/`0x5100` until
Windows fell into Automatic Repair. Those boots had Mali disabled. So the
firmware build is not the cause.

The seven `0x1A`/`0x5100` records found in the card's variable store
after r4 are not from those boots. They sit at the same offsets, with
the same values, in the 10:04 backup of the old working card
(`out/VitaPro/pro-build/fwcmp/working.img`), and r4 copied that firmware
region whole, store included. They are the old Home 22631.2715 install's
own crashes, from before November 28 10:04. So the bugcheck predates the
Pro image, the ci drivers and today's firmware builds.
`<work>/mesa-d3d/crashkit/read-card-bugchecks.py` lists
every record in a saved firmware-region image. The remaining candidates are the platform under sustained load (for
example the 1800 MHz CPU operating point, introduced after the last
successful deployment) and the new Windows build or driver set. The handheld was at 11% charge after
the r4 boots, and it had been draining through the day's long applies, so
a battery sagging under sustained load is a third candidate.

A module-by-module comparison rules out the firmware build. It compared
`working.img`, r3 and a fresh build of the current tree, ignoring build
paths. Only two code changes separate them:
- **Early panel power.** `PlatformEarlyInit` powers the LCD supply and
  releases the touch reset on every boot.
- **Live HPD.** HDMI selection by live hot-plug (`PcdHdmiRequireLiveHpd`).

Everything else is identical:
- **The tables:** the ACPI tables (all 13, disassembled), the PCD database
  and the UEFI settings.
- **The boot chain:** SPL, BL31 and the DTB.
- **Runtime drivers:** every driver that stays alive after
  ExitBootServices.

The SpiLib change has no binary effect on the Vita Pro. A rebuild with
both changes reverted matches `working.img` byte for byte, apart from
build metadata. Since `working.img` itself saw the 0x1A, no firmware
change since then is the cause.

The 1800 MHz point is the strongest lead.
- **Unraised rails.** `VitaPro.dsc` runs both clusters at 1800 MHz "at
  the board's inherited CPU rail settings". `CpuPerf.c` confirms nothing
  raises `vdd_cpu_big_s0` (BUCK1) or `vdd_cpu_lit_s0` (BUCK3) at boot;
  only `CpuMaxFreq.c` does, and only for "Max".
- **Little margin.** Mainline `rk3576.dtsi` uses 825 mV for the A53
  cluster at 1800 MHz, against 750 mV at 1608 MHz. The only rail reading
  on record, 850 mV, came from a 1608 MHz boot.
- **Fits the symptom.** An undervolted CPU under sustained load fails as
  random memory corruption, which matches `0x1A`/`0x5100`.
- **CPU idle is ruled out.** The default "CPU Idle States" setting
  installs a WFI-only `_LPI`, so Windows never calls PSCI CPU_SUSPEND.

Test firmware is built at 1608 MHz, and at 1800 MHz with BUCK1 and BUCK3
raised to at least 875 mV first. The images are in
`<work>/cpu-idle-sleep/firmware/`. They come from a clean
tree with only the rail patch.
- **Rail log.** Every boot writes the variable `VitaCpuRailLog`
  (`06c3e6c8-1496-4948-a61b-371b9e0488be`), recording the RK806 ID, the
  BUCK1 and BUCK3 selectors before and after any raise, and the
  requested and read-back CPU rates.
- **Persistence.** `RkFvbDxe` writes the store to the FIT `nvdata` at
  ReadyToBoot, on each later image load, and on reset. So the history
  sits next to the `BugCheckCode` records.
- **Reader.** `rail-test/read-rail-log.py` prints both from a saved
  firmware region.

The PL330 DMA engine is a second lead. The old Home install that crashed
seven times ran the full woa-rk3576 audio stack: `pl330dma` on DMA0,
`rk3xi2sbus` on SAI1, `csaudiork3x` and the ES8388 driver. The r3 Setup
crash came during PnP device installation, when those drivers start. DMA
writing into memory Windows has reused is a classic cause of
`0x1A`/`0x5100`. A load test with those drivers disabled, at 1800 MHz,
separates the two leads.

Decided November 28: the CPU stays at 1800 MHz, where this ISO has run
without issue, and lower-frequency tests are not run. The 1608 MHz image
is kept only for reference.

The HDMI audio, hot-plug and dual-display work is in
`<work>/hdmi-audio-dual/`. Findings:
- **Hot-plug needed the Vita panel.** None of the 13 upstream Mali
  commits after 0.5.0 fix hot-plug. 0.5.0 switched to HDMI on DSI boots
  only for the TaishanPi's 800×1280 panel; a patch adds the Vita's
  1080×1920 TD4310.
- **Dual display uses VP1.** The panel moves to VP1, as in the vendor
  kernel; a host test passes 224 checks.
- **HDMI audio already exists upstream.** The preset, `Sai.asl` and the
  `csaudiork3x` HDMI topology were all present but switched off on the
  Vita. An edk2 patch turns on the preset and adds DMA2 and SAI6. Hold it
  until the DMA lead is settled.

The 10:04 full backup of the working Home 22631.2715 install was
restored to the main card. Every byte was written and read back. It ran
clean under load, and the card's store gained no new `0x1A`. The card
stays on this install and ISO for now. The Pro image waits until the CPU
rail and PL330 tests settle the `0x1A`, since the old install crashed the
same way, only less often under lighter use.

On HDMI, the first desktop with the ci Mali driver (`1.53.16.146`)
stayed black. The cursor moved and Ctrl+Alt+Del responded.

The Mali trace shows the driver did start: it read the monitor's EDID,
committed 1920×1280 at 60 Hz, and received presents and cursor updates.
Three display defaults changed since 0.5.0: the vsync timer, a 3840×2160
framebuffer reservation, and HDMI 2.0 scrambling.

The card was given `C:\VitaMali\gpu.disable`, so the next boot uses Basic
Display, and `C:\VitaTools\MaliFix` holds two steps:
1. `Try-MaliLegacySettings` restores those three settings.
2. `Rollback-Mali050` installs the 0.5.0 package.
[Mali fix scripts](Platform/Anbernic/VitaPro/WindowsDrivers/MaliGuard/MaliFix)

Read the bugcheck variables after any unexplained restart. They live in
the FIT `nvdata` image, at 0x1550048 in the card's firmware region.

Findings from the build:
- **Two certificate sets.** woa-rk3576 test certificates change between
  builds. The 0.5.0 and ci certificates have the same subjects but
  different fingerprints. An image that mixes the two must ship both: the
  0.5.0 woa certificate is renamed `woa-rk3576-050.cer`.
- **Mali version numbers went down.** The ci Mali package is
  `1.53.16.146`, numerically lower than 0.5.0's `7.11.32.717`. Windows
  ranks the newer date first. After an in-place update, check the bound
  version.
- **The patched drivers needed no rebuild.** The upstream changes to
  rk3xspi, rk3xsaradc and es8323 since 0.5.0 are a KMDF 1.31 retarget and
  DIRID 13. Both matter only on Windows 10, and the Vita Pro builds already
  use DIRID 13. Patches 0001 to 0003 still apply to upstream `f0d40f6`.
- **Two firmware build tools are missing.** `scripts/build.sh` needs
  `iasl`, and `scripts/package.sh` needs pyelftools. With the upstream
  `describe --tags` change, a build from this tree reports itself as
  `ci-11-g3508631`.
- **The Mali package must stay compressed.** The WINPE FAT volume has
  about 83 MB free with the 73 MB `Graphics.wim`, and the ci Mali package
  is 265 MB uncompressed.
- **No `sudo` needed to flash.** UDisks2 `OpenDevice` through polkit gives
  a desktop user write access to the card reader.

## CPU idle states and the 0x5C bugcheck

The "CPU Idle States" bugcheck is root-caused. The analysis
disassembled ntoskrnl 10.0.22621.5909 ARM64 and the RK3576 BL31 v2.14.0:
- **No always-on timer.** When a core enters a context-losing idle
  state, the HAL moves the next tick to a timer marked always-on. The
  per-core generic timer isn't always-on, and the firmware publishes no
  GTDT memory-mapped timer and no CSRT. So the HAL calls `KeBugCheckEx`
  with 0x5C, 0x113 and 0x21, the parameters recorded on the handheld.
- **BL31 is fine.** It uses the original power-state format and
  implements core power-down (0x00010000). It has no cluster power-down
  and no OS-initiated mode.
- **The option did nothing on the Vita Pro.** Its `AcpiTables.inf` never
  listed `CpuIdle*.asl`, so Windows had no `_LPI` at all.

The fix is ready to test in `<work>/cpu-idle-sleep/`:
- **Firmware.** A CSRT always-on timer (BUSTIMER0 channel 0 at
  0x2ACC0000, GSI 77, 24 MHz), and "CPU Idle States" values Disabled,
  Core power-down and Diagnostic GTDT. A new "Modern Standby (S0 Idle)"
  option sets the FADT `LOW_POWER_S0_IDLE_CAPABLE` flag; it is off by
  default.
- **HAL extension.** `HalExtRk3576Timer` registers that timer as
  `TIMER_ALWAYS_ON` and installs on `ACPI\RKCP0A40`. It is signed with a
  test certificate that carries the HAL-extension EKU. Whether winload
  accepts that certificate is the main risk.
- **Drivers.** The battery, touch, gamepad and accelerometer drivers
  (`1.0.0.20`) stop polling while the display is off. Otherwise they keep
  every core busy in Modern Standby.

Sleep still needs work in the USB-C service (250 ms poll), `rk3xsaradc`
(100 ms poll), `dwcmshc` (empty context save and restore), `rk3xgpio`,
rtw89 resume, and the Mali 0.5.0 vsync timer. The details are in that
folder's `STATUS.md`.

## CPU frequency scaling and SD card speed

Two kits are ready to test. Both are built from the current tree with the
`hdmi-nldo3-test` variant, and both are opt-in.

**CPU frequency and voltage scaling** (`<work>/cpu-dvfs/`).
Windows gets no `_CPC` or `_PSS`, so before this the clusters ran at the
boot clock all the time.
- **Firmware.** Both clusters boot at 1200 MHz. A new device,
  `\_SB.CPFQ` (`RKCP0CF1`), hands a driver three things: the RK806 on
  I²C1, the SCMI shared memory at `0x4010F000` (SMC `0x82000010`, clocks
  10 and 11), and the thermal zones. A volatile `VitaCpuTopOpp` variable
  allows the top OPPs on a plain RK3576.
- **Driver.** `vitacpufreq` samples per-cluster load every 40 ms and
  steps through the mainline OPPs. Going up, it raises the BUCK first (25
  mV over the OPP voltage); going down, it lowers the clock first. Each
  rail write is read back. After 5 faults, or when the device stops, it
  returns both clusters to 1200 MHz.
- **Clock and voltage.** TF-A's PVTPLL makes the real clock follow the
  rail, so the rail is what limits each OPP.

**SD card UHS-I** (`<work>/sd-uhs/`). Every UHS mode needs
the 1.8 V switch, and on RK3576 the BL31 has no SiP service for vqmmc.
On the Vita, vqmmc is `vccio_sd_s0`, RK806 PLDO5: selector `0x52`, 1.8 V
= `0x68`, 3.3 V = `0xE0`. RK3576 needs no IO-domain register for this.
- **Driver.** The test `dwcmshc` writes PLDO5 itself with a polled
  transfer on I²C1 that leaves `rk3xi2c`'s registers as it found them. The
  firmware names the PLDO in `_DSD`, and only when its setup option is on.
- **Card power.** The card's supply, GPIO0_B6 (`vcc3v3_sd_s0`), also
  powers TF2, so Windows never power-cycles the card. Once the card is at
  1.8 V it stays there.
- **Firmware reset at boot.** The firmware puts PLDO5 back to 3.3 V,
  reads it back, and only then power-cycles the card, before UEFI uses
  it. Whether the BootROM can read a card left at 1.8 V across a warm
  restart is still to be seen.
- **Firmware I2C leftovers.** The firmware's I²C driver leaves STOP set in
  CON and START enabled in IEN after a transfer. So an idle check for that
  controller can't trust those bits.

## Future project

### Rebuild and validate the Mali-G52 Windows driver

Use `7.11.32.717` as the Vita Pro baseline. The kernel driver and ARM64
user-mode DLL in the local setup payload match the `woa-rk3576` 0.5.0
bundle byte for byte. Its manifest identifies `wddm-mali-g52` commit
`2678be48c56c02c9296258cb167a3904ab125b43` and CI run `45956732899`.
[Driver bundle](https://github.com/gahingwoo/woa-rk3576/releases/tag/0.5.0) ·
[Driver build](https://github.com/gahingwoo/wddm-mali-g52/actions/runs/45956732899)

The source is in the separate `wddm-mali-g52` repository, checked out locally
under `third_party/wddm-mali-g52`. The project first ran Mesa Panfrost on
Windows through the `malikm` kernel driver and a Windows compatibility shim.
The current `maliwddm` WDDM miniport reuses that GPU code and drives display
output. Its user-mode DLLs come from patched Mesa 26.2.0 with Panfrost and the
`d3d10umd` frontend. The firmware powers the GPU and exposes `ACPI\RKCP7402`
for driver binding.
[Driver source and history](https://github.com/gahingwoo/wddm-mali-g52/blob/a89fc3aa581cbaf601dd91384142b1017014359d/docs/M3.md) ·
[GPU ACPI resources](Silicon/Rockchip/RK3576/AcpiTables/Gpu.asl)

1. **Build or obtain a complete package.** Use the upstream
   `wddm-mali-g52-driver-arm64` artifact for an update. For a source change,
   use `drivers/maliwddm/display.c` and `scanout.c` for Windows rotation and
   display output, the Vita Pro DSDT for panel and backlight resources, and
   `mesa-patches/` for rendering. The upstream workflows build the ARM64
   kernel driver with WDK/MSBuild, build the matching Mesa DLLs, and
   test-sign the assembled package. A Mesa upgrade also needs a plan for
   `d3d10umd`, which upstream removed after the pinned release.
   [Kernel build and packaging](https://github.com/gahingwoo/wddm-mali-g52/blob/a89fc3aa581cbaf601dd91384142b1017014359d/.github/workflows/ci.yml) ·
   [Mesa build](https://github.com/gahingwoo/wddm-mali-g52/blob/a89fc3aa581cbaf601dd91384142b1017014359d/.github/workflows/mesa.yml) ·
   [Vita Pro DSDT](Platform/Anbernic/VitaPro/AcpiTables/Dsdt.asl)
2. **Validate on the spare card.** On Windows 11 23H2 ARM64, use the
   package's matching test certificate, install the full package, reboot,
   and verify the driver version bound to `ACPI\RKCP7402`. Keep the baseline
   package and Basic Display recovery available. Install the
   [Mali boot guard](Platform/Anbernic/VitaPro/WindowsDrivers/MaliGuard/README.md)
   after the package so that a failed start falls back to Basic Display on
   the next boot. Check HDMI acceleration,
   then boot without HDMI and verify internal-panel output and orientation
   in WinPE, early Windows boot, Setup, and the desktop.
   [Driver installation and verification](https://github.com/gahingwoo/wddm-mali-g52/blob/a89fc3aa581cbaf601dd91384142b1017014359d/drivers/maliwddm/INSTALL.txt)
3. **Update deployment packaging.** `BuildSetupDisplayImage.py` expects
   `certs/` and `drivers/` at the ZIP root. The 0.5.0 release ZIP puts both
   under `rk3576-drivers/`. Teach the builder to accept the release layout
   before using it to produce and test a fresh deployment image.
   [Vita Pro setup image builder](Platform/Anbernic/VitaPro/WindowsDrivers/SetupDisplay/BuildSetupDisplayImage.py)

#### Mesa 26.3.1 port

The experimental port targets the official Mesa 26.3.1 source archive. It
reverses the build-related parts of Mesa commit `1f9af627b12f`, restoring
the `d3d10umd` frontend, DLL target, WDK compatibility headers, and Meson
option. The rebased `wddm-mali-g52` changes retain TGSI for the frontend
and move the Windows texture-copy policy and counters into the new
Panfrost blitter. The port uses the current Panfrost buffer wait and batch
interfaces. The initial conflict in `0003` was in the Panfrost texture
lowering code. A three-way merge from the 26.2.0 baseline also exposed
changes to batch submission, resource copies, and compiler bitfields.
[Mesa 26.3.1 release notes](https://docs.mesa3d.org/relnotes/26.3.1.html) ·
[Frontend removal](https://gitlab.freedesktop.org/mesa/mesa/-/commit/1f9af627b12f6085768b0363b4b8708f685ef063) ·
[Restore patch](Platform/Anbernic/VitaPro/WindowsDrivers/Mesa/0001-restore-d3d10umd.patch) ·
[Mali patch](Platform/Anbernic/VitaPro/WindowsDrivers/Mesa/0002-port-mali-wddm.patch)

Prepare a fresh source tree with the official tarball and the driver
checkout at `a89fc3aa581cbaf601dd91384142b1017014359d`. The script verifies
the release checksum, applies the Mesa patches for Direct3D, Rusticl, and
PanVK, and copies the matching video, ABI, and Win32 compatibility files
from that checkout.

```sh
Platform/Anbernic/VitaPro/WindowsDrivers/Mesa/PrepareMesa2631.sh \
  /path/to/mesa-26.3.1.tar.xz third_party/wddm-mali-g52 /path/to/mesa-26.3.1
```

Linux Panfrost and softpipe libraries and the native shader build tools
compiled. The Bifrost packing test reported zero mismatches across
100,000 rounds for each of five structures. Clang 22 and the 26100 SDK/WDK
produced a Windows ARM64 `libgallium_d3d10.dll` with the Direct3D frontend,
Panfrost, softpipe, and the VDPU383 backend. All 49 PE export names and
ordinals match the 26.2.0-based `maliumd_arm64.dll`, including
`OpenAdapter10` and `OpenAdapter10_2`. The DLL is unsigned and its runtime
behavior still needs testing on Windows.

Enable `-Dgallium-d3d10umd=true` with `-Dgallium-drivers=softpipe,panfrost`
and build `src/gallium/targets/d3d10umd/libgallium_d3d10.dll`. For a
Linux-to-Windows cross-build, also set
`-Dmesa-clc=system -Dprecomp-compiler=system`. Put Linux builds of
`mesa_clc` and `vtn_bindgen2` on `PATH`, but use a Windows
`panfrost_compile.exe` run under Wine (an x64 build is enough).

`panfrost_compile` writes each precompiled libpan kernel behind a raw dump
of `bifrost_precompiled_kernel_info`. That struct is 1104 bytes with
GCC's Linux ABI and 1112 with MSVC or clang-cl, because GCC packs the
`ENUM_PACKED` enums. A Linux-built tool therefore makes the Windows DLL
read the binary size from the wrong offset. To check a build: in
`libpan_shaders_v7.c`, `panlib_fill_0_default` is `[310]` words with
the Windows layout and `[308]` with the Linux one.

The existing `out/mesa-26.3.1/libgallium_d3d10.dll`, and so the
`mesa-d3d` package, has the Linux layout. In the DLL, the kernels sit
exactly 1104 bytes apart. The defect is latent for Direct3D:
- the kernels upload only on first use;
- `panlib_copy_mem` sits behind the Windows CPU-copy path in
  `pan_blitter.c`;
- `panlib_indirect_dispatch` needs compute, and `d3d10umd`'s dispatch
  entry points are no-ops.

Fix it before any rebuild, and before any Vulkan use. `mesa-d3d`'s
`tools/check_libpan_abi.py` checks a DLL. The local
cross-build used LLD, the static ARM64 CRT, and disabled zlib. Meson 1.10.1
emitted `/MACHINE:arm` for this cross file, so the local build used
`/MACHINE:ARM64` for both the librarian and linker. Bifrost's shader dump
needed a Windows path limit and binary output after upstream moved it to
`bifrost_nir.c`. The release build also needed the Windows assertion-hook
declaration for the TGSI diagnostics.

Rusticl uses the Windows pipe loader to open Mali through the existing
`maliwddm` adapter. Its Meson options include `-Dgallium-rusticl=true`,
`-Dllvm=enabled`, `-Dspirv-tools=enabled`, and `-Dstatic-libclc=all`.
The Windows build needs Rust and bindgen, an ARM64 LLVM and Clang build,
SPIRV-Tools, an LLVM SPIR-V translator built against the same LLVM version,
and the libclc SPIR-V libraries. The Khronos loader is a separate DLL.
[Rusticl source patch](Platform/Anbernic/VitaPro/WindowsDrivers/Mesa/0003-port-rusticl.patch) ·
[Original OpenCL build recipe](https://github.com/gahingwoo/wddm-mali-g52/blob/a89fc3aa581cbaf601dd91384142b1017014359d/.github/workflows/opencl.yml)

PanVK uses Mesa 26.3.1's `pan_kmod` sync provider on Windows with the
Mali libdrm shim. The device clones that provider for Vulkan synchronization.
This replaces the downstream provider setup that ran in the Vulkan device
constructor. Build with `-Dvulkan-drivers=panfrost` and include the DirectX
headers used by the Windows swap chain.
[PanVK source patch](Platform/Anbernic/VitaPro/WindowsDrivers/Mesa/0004-port-panvk.patch)

A PanVK test package is ready in `<work>/panvk/`. It is the
0.5.0 Mali package (`7.11.34.2631`) with only the Vulkan driver, its
JSON manifest, the INF version and the catalog changed. It also includes
Vulkan smoke tests and an installer. Findings:
- **Kernel ABI.** Its `panfrost_compile` was a Windows build, so the
  libpan kernels have the Windows layout. Under Wine, a Linux-built tool
  crashed PanVK at the first kernel upload.
- **Missing include.** Patch 0004 also needs `include/meson.build` to add
  `win32-compat` when `vulkan-drivers=panfrost`. Without it, 312 files fail
  to compile. The fix is `patches/0005` in that folder.
- **Vulkan 1.3.** Mesa 26.3.1 PanVK advertises Vulkan 1.3 on the G52,
  where 26.2 said 1.0. It is still behind
  `PAN_I_WANT_A_BROKEN_VULKAN_DRIVER` and non-conformant.
- **No Vulkan loader.** The 22631.5909 image has no
  `System32\vulkan-1.dll`, so the kit bundles Khronos loader 1.4.363
  (ARM64, built with clang-cl). An elevated loader ignores
  `VK_DRIVER_FILES` and `VK_LOADER_DEBUG`.
- **Unchanged kernel interface.** The shim, ABI headers and `maliwddm`
  source at a89fc3a match 0.5.0's 2678be48, so the new driver uses 0.5.0's
  kernel interface unchanged.
- **Missing certificate.** The Pro image's `VitaHardware\Certs` carries
  only the ci Mali certificate (`C0:7F…`). Anything staging the 0.5.0 Mali
  package must also trust its signer (`1E:CC…`). The `MaliFix` rollback
  and the PanVK installer import it.

Run the upstream Direct3D, OpenCL, and Vulkan smoke tests and the spare-card
checks above before packaging a replacement driver. The full OpenGL and
x64/x86 builds still need verification.

A test package is ready in `<work>/mesa-d3d/`. It is the
0.5.0 Mali package (`7.11.33.2631`), with `maliumd_arm64.dll` replaced by
the Mesa 26.3.1 build. The image hash matches the build exactly. It is
signed with the Vita test signer, and Inf2Cat under Wine reported no
errors or warnings. It also contains six ARM64 smoke tests with
`Run-D3DSmoke.ps1`, plus install and rollback scripts. Findings from
packaging it:
- **The DLL matches the a89fc3aa shim.** The kernel interface (`include/`,
  `win32-compat/`, `video/`) is identical between 2678be48 (0.5.0) and
  a89fc3aa. The DLL carries a89fc3aa's shim, without 8c9df5b's batched
  frees, so rebuild from a89fc3aa.
- **Exports and imports match.** All 49 export names and ordinals match.
  The imports are a subset of 0.5.0's, with no VC++ runtime. Every import
  and runtime D3DKMT lookup resolves against the 22631.5909 ARM64 DLLs.
- **The catalog writer is cross-checked.** Its hash method reproduces all
  15 hashes in Inf2Cat's own 0.5.0 catalog.
- **Ranking.** The ci Mali package has the same date, so this package
  outranks it only by version. A rollback to 0.5.0 must delete both
  newer packages.
- **x64 and x86 are untested.** x64 and x86 programs keep 0.5.0's 26.2.0
  user-mode drivers, while ARM64 programs and DWM use 26.3.1.

## Upstream references

Use the RK3576 Windows tree for matching GPIO, I²C, storage, audio, and
power-key implementations. Use the RK3588 EDK2 and WoR trees as firmware
and driver references, and check the Vita Pro wiring, resources, and
Windows target before adopting their changes.
[RK3576 Windows drivers](https://github.com/gahingwoo/woa-rk3576) ·
[RK3588 EDK2](https://github.com/edk2-porting/edk2-rk3588) ·
[WoR Rockchip drivers](https://github.com/worproject/Rockchip-Windows-Drivers/tree/master) ·
[RK3576 NPU](https://github.com/gahingwoo/woa-rk3576-npu) ·
[rtw89-win](https://github.com/Meari-Prototype/rtw89-win)

The OnePlus Open Windows port is a reference for recovery and reliability
patterns on another handheld. Its GPU boot task with a `gpu.disable`
fallback is the model for the Mali boot guard. Its touch fixes show why a
driver should not latch a start failure. Its power notes measure each
change in watts. Separately, rtw89-win's Bluetooth driver binds a USB
radio (`USB\VID_13D3&PID_3572`), so it does not cover the Vita Pro's
UART6 H5 radio.
[OnePlus Open Windows](https://github.com/kevinshroff/oneplus-open-windows)
