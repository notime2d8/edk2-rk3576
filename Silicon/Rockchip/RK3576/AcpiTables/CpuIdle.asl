/** @file
 *
 *  Secondary System Description Table (SSDT): CPU idle states (_LPI) for the
 *  eight RK3576 cores, entered through PSCI CPU_SUSPEND.
 *
 *  Installed only when "CPU Idle States" is set to "Core power-down" (1) or
 *  the GTDT diagnostic (2) in setup (PcdAcpiCpuIdleStates, off by default):
 *  RK3576AcpiPlatformDxe skips any SSDT with OEM table ID "RKLPI" otherwise
 *  and installs CpuIdleWfi.asl ("RKWFI") in its place, which has state 0
 *  below and nothing else.
 *
 *  Windows: bugcheck 0x5C (cause found)
 *  ------------------------------------
 *  With this table alone Windows 11 23H2 does not boot: 2026-11-26, TaishanPi
 *  3M and ROCK 4D, HAL_INITIALIZATION_FAILED (0x5C), parameters 0x113,
 *  0x21, 0xFFFFF79C0001C1F8, 0.  The same boot with CpuIdleWfi.asl works.
 *
 *  The cause, from ntoskrnl 10.0.22621.5909 arm64 (the HAL is in the
 *  kernel on arm64):
 *
 *    - HalProcessorIdle's prepare step, for an idle state the processor
 *      driver did not mark as keeping the clock timer, checks the clock
 *      timer's capabilities.  The clock timer is the per-core generic timer,
 *      registered with TIMER_PER_PROCESSOR and, because the GTDT does not
 *      mark it Always-On, without TIMER_ALWAYS_ON (nthalext.h 0x8000).
 *    - It then hands the next tick to the HAL's always-on timer.  The HAL
 *      looks for one at timer role selection (TIMER_ALWAYS_ON plus one-shot,
 *      periodic or pseudo-periodic, not idle- or performance-state
 *      variant).  This firmware gave it no candidate: no GTDT platform
 *      timer, no CSRT.
 *    - With that pointer NULL it calls KeBugCheckEx (0x5C, 0x113, 0x21,
 *      <clock timer>, 0).  Parameter 3 is the clock timer's HAL object.
 *
 *  State 1 is the first state that loses core context, so it is the first
 *  that takes this path.  The fix is a real always-on timer, not a
 *  different _LPI value: the core's timer really stops.
 *
 *    - Csrt.aslc publishes BUSTIMER0 channel 0 (0x2ACC0000, GSI 77, 24 MHz),
 *      the timer Linux uses for the same purpose, in a CSRT resource group
 *      VEN_RKCP&DEV_0A40.  Installed with this table only for setting 1.
 *    - The HalExtRk3576Timer HAL extension (Windows package, installed on
 *      \_SB.ATMR, ACPI\RKCP0A40, below) registers it with TIMER_ALWAYS_ON.
 *      winload loads it through the OSExtensionDatabase entry its INF
 *      writes.  Install the package before turning this option on.
 *
 *  Setting 2 keeps the old experiment as a diagnostic: the GTDT per-core
 *  timers are marked Always-On (RK3576AcpiPlatformDxe.c,
 *  CpuIdleGtdtAlwaysOn) and the CSRT is left out.  That avoids the bugcheck
 *  without the HAL extension, but the flag is false: a core sleeping with
 *  a pending timer wakes late.
 *
 *  The states
 *  ----------
 *
 *  Two per core, the same on both clusters:
 *
 *    0  WFI         FFH address 0xFFFFFFFF: plain WFI (Arm FFH specification,
 *                   DEN0048, _LPI entry method).  OSPM wants it first.
 *    1  CorePwrDn   FFH address 0x00010000: the PSCI power_state for
 *                   CPU_SUSPEND, power level 0 (core), state type 1 (power
 *                   down), state ID 0.  This is mainline's
 *                     CPU_SLEEP: cpu-sleep {
 *                       arm,psci-suspend-param = <0x0010000>;
 *                       entry-latency-us = <120>;
 *                       exit-latency-us = <250>;
 *                       min-residency-us = <900>;
 *                       local-timer-stop; };
 *                   (rk3576.dtsi), which every cpu@ node lists in
 *                   cpu-idle-states.  Wake latency is entry + exit, the way
 *                   Linux's dt_idle_states.c turns the two into one.
 *
 *  What BL31 does with them (TF-A v2.14, plat/rockchip).  Checked against
 *  the BL31 scripts/package.sh actually packages, binaries/bl31.elf
 *  "v2.14.0(release):de38734", built Apr 19 2026, by disassembly:
 *    - psci_cpu_suspend() rejects any power_state bit outside 0x0301FFFF
 *      (the original format: state ID 15:0, type 16, level 25:24); OSI mode
 *      is not built in, so the platform-coordinated _LPI here is right.
 *    - rockchip_validate_power_state(): level 3 is invalid; a standby
 *      (type 0) state is valid only at level 0 and is rockchip_cpu_standby,
 *      a plain WFI at EL3, no deeper than state 0; a power-down state sets
 *      every level up to the requested one to OFF and the rest to
 *      retention; the state ID must be 0.
 *    - rockchip_pwr_domain_suspend() with only the core OFF disables the
 *      GICv2 CPU interface and calls cpus_power_domain_off() (WFI-triggered
 *      PMU power-down).  A cluster OFF (0x01010000) is accepted but nothing
 *      powers the cluster down, so no cluster state is offered.
 *    - common/plat_pm.c rockchip_validate_power_state() takes the original
 *      (not extended) power_state format and wants state ID 0.  Power down
 *      at level 0 asks for the core OFF and the cluster and system in
 *      retention.
 *    - rockchip_pwr_domain_suspend() disables this core's GIC CPU interface
 *      and calls rk3576/drivers/pmu/pmu.c rockchip_soc_cores_pwr_dm_suspend(),
 *      which arms the PMU's automatic power-down on WFI with wake-up on an
 *      interrupt (core_pwr_wfi_int).  The core comes back through BL31's
 *      warm entry point and rockchip_pwr_domain_suspend_finish() enables the
 *      CPU interface again.
 *    - rk3576 implements no cluster-level suspend (it does not override the
 *      weak rockchip_soc_hlvl_pwr_dm_suspend), so there is no cluster state
 *      here and the processor containers get no _LPI.
 *
 *  GICv2
 *  -----
 *  RK3576 has a GIC-400 (GICv2), not RK3588's GICv3.  There is no
 *  redistributor to lose, and the distributor stays powered, so the
 *  architectural context lost flags say "core context" only (bit 0) and
 *  nothing about GICR (bit 2) or GICD (bit 3).  Each core's banked CPU
 *  interface is saved and restored by BL31 around the power down, not by the
 *  OS.  The wake-up is the PMU's, on the core's interrupt line from the GIC,
 *  which is the same path Linux uses on this SoC with the DT state above.
 *
 *  The timer
 *  ---------
 *  The core's generic timer stops while the core is powered down
 *  (local-timer-stop above; Linux on arm64 treats core-context-lost the same
 *  way, arch_get_idle_state_flags()).  The GTDT does not mark the per-core
 *  timers always-on and RK3576 has no memory-mapped generic timer frame.
 *  Linux uses the Rockchip timer at 0x2acc0000 as its broadcast timer;
 *  Windows gets the same timer through Csrt.aslc and the HalExtRk3576Timer
 *  HAL extension (see "Windows: bugcheck 0x5C" above).
 *
 *  _OSC
 *  ----
 *  Linux uses _LPI only when the platform-wide \_SB._OSC grants
 *  "Platform Coordinated LPI" (bit 7; OSC_SB_PCLPI_SUPPORT,
 *  drivers/acpi/bus.c).  The DSDT has no \_SB._OSC, so this table brings
 *  one, granting that bit and nothing else.
 *
 *  Copyright (c) 2026, Jiaxing Hu <gahing@gahingwoo.com>
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

DefinitionBlock ("CpuIdle.aml", "SSDT", 2, "RKCP  ", "RKLPI   ", 1)
{
  External (\_SB.PKG0, DeviceObj)
  External (\_SB.PKG0.CLU0.CPU0, DeviceObj)
  External (\_SB.PKG0.CLU0.CPU1, DeviceObj)
  External (\_SB.PKG0.CLU0.CPU2, DeviceObj)
  External (\_SB.PKG0.CLU0.CPU3, DeviceObj)
  External (\_SB.PKG0.CLU1.CPU4, DeviceObj)
  External (\_SB.PKG0.CLU1.CPU5, DeviceObj)
  External (\_SB.PKG0.CLU1.CPU6, DeviceObj)
  External (\_SB.PKG0.CLU1.CPU7, DeviceObj)

  Scope (\_SB)
  {
    //
    // Platform-wide _OSC (ACPI 6.5, 6.2.11.2).  Arg3 is the capabilities
    // buffer: DWORD 0 status, DWORD 1 the OS's support bits.  Grant bit 7
    // (_LPI, platform coordinated) and clear the rest.
    //
    Method (_OSC, 4, NotSerialized)
    {
      CreateDWordField (Arg3, 0x00, STS0)
      If (Arg0 == ToUUID ("0811b06e-4a27-44f9-8d60-3cbbc22e7b48"))
      {
        If (Arg1 != One)
        {
          STS0 |= 0x0A          // unrecognized revision
          Return (Arg3)
        }

        If (SizeOf (Arg3) < 8)
        {
          STS0 |= 0x02          // _OSC failure
          Return (Arg3)
        }

        CreateDWordField (Arg3, 0x04, CAP0)
        If ((CAP0 & ~0x80) != Zero)
        {
          STS0 |= 0x10          // capabilities masked
        }

        CAP0 &= 0x80
        Return (Arg3)
      }

      STS0 |= 0x06              // unrecognized UUID
      Return (Arg3)
    }

    //
    // Install target for the HalExtRk3576Timer package (ACPI\RKCP0A40), the
    // HAL extension that registers the CSRT always-on timer (Csrt.aslc).  It
    // has no resources; the package only writes the OSExtensionDatabase
    // entry winload reads.  Present in both CPU idle SSDTs so the package
    // can be installed while the option is still off.
    //
    Device (ATMR)
    {
      Name (_HID, "RKCP0A40")
      Name (_UID, Zero)
      Method (_STA, 0, NotSerialized) { Return (0x0F) }
    }

    Scope (PKG0)
    {
      Name (PLPI, Package () {
        0,                      // Version
        0,                      // Level Index
        2,                      // Count
        Package () {            // State 0: WFI
          1,                    // Min Residency (us)
          1,                    // Worst Case Wakeup Latency (us)
          1,                    // Flags: enabled
          0,                    // Arch Context Lost Flags: none
          0,                    // Residency Counter Frequency
          0,                    // Enabled Parent State: none
          ResourceTemplate () { // Entry Method: FFH, WFI
            Register (FFixedHW, 0x20, 0x00, 0xFFFFFFFF, 0x03)
          },
          ResourceTemplate () { // Residency Counter: none
            Register (SystemMemory, 0, 0, 0, 0)
          },
          ResourceTemplate () { // Usage Counter: none
            Register (SystemMemory, 0, 0, 0, 0)
          },
          "WFI"
        },
        Package () {            // State 1: core power down
          900,                  // Min Residency (us): min-residency-us
          370,                  // Worst Case Wakeup Latency (us): entry 120 + exit 250
          1,                    // Flags: enabled
          1,                    // Arch Context Lost Flags: core context only (GICv2)
          0,                    // Residency Counter Frequency
          0,                    // Enabled Parent State: none
          ResourceTemplate () { // Entry Method: FFH, PSCI CPU_SUSPEND power_state
            Register (FFixedHW, 0x20, 0x00, 0x00010000, 0x03)
          },
          ResourceTemplate () { // Residency Counter: none
            Register (SystemMemory, 0, 0, 0, 0)
          },
          ResourceTemplate () { // Usage Counter: none
            Register (SystemMemory, 0, 0, 0, 0)
          },
          "CorePwrDn"
        }
      })
    }
  }

  Scope (\_SB.PKG0.CLU0.CPU0) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
  Scope (\_SB.PKG0.CLU0.CPU1) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
  Scope (\_SB.PKG0.CLU0.CPU2) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
  Scope (\_SB.PKG0.CLU0.CPU3) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
  Scope (\_SB.PKG0.CLU1.CPU4) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
  Scope (\_SB.PKG0.CLU1.CPU5) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
  Scope (\_SB.PKG0.CLU1.CPU6) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
  Scope (\_SB.PKG0.CLU1.CPU7) { Method (_LPI, 0, NotSerialized) { Return (\_SB.PKG0.PLPI) } }
}
