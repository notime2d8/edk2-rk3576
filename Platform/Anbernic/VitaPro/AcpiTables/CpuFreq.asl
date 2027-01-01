// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// RG Vita Pro CPU frequency and voltage scaling: the resources the Windows
// governor (vitacpufreq, ACPI\RKCP0CF1) needs, nothing more. Included
// inside Scope (\_SB).
//
// - The RK806 on I2C1 at 0x23, shared with the power key (PwrKey.asl). The
//   governor writes only BUCK1_ON_VSEL (0x1A, vdd_cpu_big_s0) and
//   BUCK3_ON_VSEL (0x1C, vdd_cpu_lit_s0), and reads CHIP_NAME/CHIP_VER.
// - The SCMI shared-memory page TF-A uses (PcdRkMtlMailBoxBase, rk3576.dtsi
//   scmi-shmem@4010f000). It is reserved memory in the UEFI memory map
//   (Rk3576Mem.c), so Windows never allocates it. The governor rings TF-A
//   with SMC 0x82000010 (PcdRkMtlMailBoxSmcId), as RkMtlLib does, and sets
//   the A53/A72 cluster clocks SCMI_ARMCLK_L (10) and SCMI_ARMCLK_B (11).
// - TEMP returns the three TSADC zones' _TMP (tenths of a kelvin): SoC
//   centre, big cores, little cores. Thermal.asl does the trim-corrected
//   conversion and returns 100.0 C for any reading it cannot trust.
// - CPID returns the SCMI clock IDs and the mailbox SMC function ID, so the
//   driver carries no board numbers of its own.
//
// The firmware is built with VITA_CPU_TEST=CPU1800RAILS (the VitaPro.dsc
// default): it raises BUCK1 and BUCK3 to at least 875 mV, reads them back and
// only then sets 1800 MHz. The governor can leave a rail as low as 725 mV
// (408 MHz), and the RK806 keeps its selectors across a SoC-only reset, so a
// build that set 1800 MHz on the inherited rails would not be safe with this
// device. With the setup option "CPU Maximum Frequency" at Max (the default)
// the firmware then goes on to 2208/2016 MHz at a higher voltage. The governor
// takes over from there: up to 1800 MHz, above only with VitaControl's
// "Higher CPU speeds".

Device (CPFQ) {
  Name (_HID, "RKCP0CF1")
  Name (_UID, 0)
  Name (_CCA, 0)
  Method (_STA) { Return (0xF) }

  Name (_CRS, ResourceTemplate () {
    I2cSerialBusV2 (0x0023, ControllerInitiated, 100000,
                    AddressingMode7Bit, "\\_SB.I2C1",
                    0x00, ResourceConsumer, , Shared,)
    Memory32Fixed (ReadWrite, FixedPcdGet32 (PcdRkMtlMailBoxBase), 0x1000)
  })

  Method (TEMP, 0, Serialized) {
    // A Package can only hold constants, so fill it in at run time. All six
    // zones, in Thermal.asl's order, so vitacpufreq 1.0.0.13 can throttle each
    // part on its own sensor; older drivers read only the first three.
    Local0 = Package (6) { 0, 0, 0, 0, 0, 0 }
    Local0[0] = \_SB.TZ00._TMP ()
    Local0[1] = \_SB.TZ01._TMP ()
    Local0[2] = \_SB.TZ02._TMP ()
    Local0[3] = \_SB.TZ03._TMP ()
    Local0[4] = \_SB.TZ04._TMP ()
    Local0[5] = \_SB.TZ05._TMP ()
    Return (Local0)
  }

  // Package: SMC function ID, little-cluster clock, big-cluster clock.
  Method (CPID, 0, NotSerialized) {
    Return (Package (3) { FixedPcdGet32 (PcdRkMtlMailBoxSmcId), 10, 11 })
  }
}
