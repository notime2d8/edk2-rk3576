/** @file
 *
 *  Copyright (c) 2024, Mario Bălănică <mariobalanica02@gmail.com>
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include "AcpiTables.h"

//
// _CRS window bases.  These are what rk3576.dtsi publishes, per segment:
//
//   0x01000000 0x0 0x20100000 0x0 0x20100000 0x0 0x00100000   io
//   0x02000000 0x0 0x20200000 0x0 0x20200000 0x0 0x00e00000   mem32
//
// Both identity-mapped, so the translation offsets are zero.
//
// The mem32 entry used PCIE_MEM32_BUS_BASE, pinned to segment 0, so PCI1
// would have advertised PCI0's window.  That macro is deliberately left as
// it is: Rk3576PciHostBridgeLib uses it for UEFI's own PCI enumeration,
// which works today and boots the NVMe.  Only the ACPI view changes here.
//
// No I/O window is advertised.  The firmware programs two outbound iATU
// regions, config for the device bus and mem32, so I/O port access has no
// translation behind it.  The range rk3576.dtsi uses for I/O (0x20100000,
// 1 MB) is also where the MCFG puts the device bus's config space
// (PCIE_CFG_BASE + 1 MB), so a _CRS I/O window there overlapped it.
//
#define PCIE_ROOT_COMPLEX(Segment, LegacyIrq)                                  \
  Device (PCI ## Segment) {                                                    \
    Name (_HID, "PNP0A08")                                                     \
    Name (_CID, "PNP0A03")                                                     \
    Name (_CCA, 0)                                                             \
    Name (_UID, Segment)                                                       \
    Name (_SEG, Segment)                                                       \
    Method (_BBN) {                                                            \
      If (PBOF) {                                                              \
        Return (PCIE_BUS_BASE (Segment) + PBMI)                                \
      } Else {                                                                 \
        Return (PBMI)                                                          \
      }                                                                        \
    }                                                                          \
    Name (_STA, 0xF)                                                           \
                                                                               \
    Name (_PRT, Package() {                                                    \
      Package (4) { 0x0FFFF, 0, 0, LegacyIrq },                                \
      Package (4) { 0x0FFFF, 1, 0, LegacyIrq },                                \
      Package (4) { 0x0FFFF, 2, 0, LegacyIrq },                                \
      Package (4) { 0x0FFFF, 3, 0, LegacyIrq }                                 \
    })                                                                         \
                                                                               \
    Method (_CRS, 0, Serialized) {                                             \
      Name (RBUF, ResourceTemplate () {                                        \
        WORDBUSNUMBER_BUF (00, ResourceProducer)                               \
        QWORDMEMORY_BUF (01, ResourceProducer)                                 \
        QWORDMEMORY_BUF (02, ResourceProducer)                                 \
      })                                                                       \
      WORD_SET (                                                               \
        00,                                                                    \
        _BBN,                                                                  \
        PBMA - PBMI + 1,                                                       \
        0                                                                      \
      )                                                                        \
      QWORD_SET (                                                              \
        01,                                                                    \
        PCIE_MEM32_BASE (Segment),                                             \
        PCIE_MEM32_SIZE,                                                       \
        PCIE_MEM32_TRANSLATION (Segment)                                       \
      )                                                                        \
      QWORD_SET (                                                              \
        02,                                                                    \
        PCIE_MEM64_BASE (Segment),                                             \
        PCIE_MEM64_SIZE,                                                       \
        0                                                                      \
      )                                                                        \
      Return (RBUF)                                                            \
    }                                                                          \
                                                                               \
    Device (RES0) {                                                            \
      Name (_HID, "AMZN0001")                                                  \
      Name (_CID, "PNP0C02")                                                   \
      Name (_UID, Segment)                                                     \
      Method (_CRS, 0, Serialized) {                                           \
        Name (RBUF, ResourceTemplate () {                                      \
          QWORDMEMORY_BUF (00, ResourceProducer)                               \
        })                                                                     \
        QWORD_SET (00, PCIE_DBI_BASE (Segment), PCIE_DBI_SIZE, 0)              \
        Return (RBUF)                                                          \
      }                                                                        \
    }                                                                          \
                                                                               \
    Device (RES1) {                                                            \
      Name (_HID, "PNP0C02")                                                   \
      Name (_UID, Segment + 1)                                                 \
      Method (_CRS, 0, Serialized) {                                           \
        Name (RBUF, ResourceTemplate () {                                      \
          QWORDMEMORY_BUF (00, ResourceProducer)                               \
        })                                                                     \
        QWORD_SET (00, PCIE_CFG_BASE (Segment), PCIE_CFG_SIZE , 0)             \
        Return (RBUF)                                                          \
      }                                                                        \
    }                                                                          \
                                                                               \
    Name (SUPP, Zero) /* PCI _OSC Support Field value */                       \
    Name (CTRL, Zero) /* PCI _OSC Control Field value */                       \
                                                                               \
    Method (_OSC, 4) {                                                         \
      If (Arg0 == ToUUID ("33DB4D5B-1FF7-401C-9657-7441C03DD766")) {           \
        /* Create DWord-adressable fields from the Capabilities Buffer */      \
        CreateDWordField (Arg3, 0, CDW1)                                       \
        CreateDWordField (Arg3, 4, CDW2)                                       \
        CreateDWordField (Arg3, 8, CDW3)                                       \
                                                                               \
        /* Save Capabilities DWord2 & 3 */                                     \
        SUPP = CDW2                                                            \
        CTRL = CDW3                                                            \
                                                                               \
        /* Mask out native hot plug control */                                 \
        CTRL &= 0x1E                                                           \
                                                                               \
        /* Always allow native PME, AER and Capability Structure control */    \
        /* Never allow SHPC and LTR control */                                 \
        CTRL &= 0x1D                                                           \
                                                                               \
        /* Unknown revision */                                                 \
        If (Arg1 != 1) {                                                       \
          Cdw1 |= 0x08                                                         \
        }                                                                      \
                                                                               \
        /* Capabilities bits were masked */                                    \
        If (CDW3 != CTRL) {                                                    \
          CDW1 |= 0x10                                                         \
        }                                                                      \
                                                                               \
        /* Update DWORD3 in the buffer */                                      \
        CDW3 = CTRL                                                            \
        Return (Arg3)                                                          \
      } Else {                                                                 \
        /* Unrecognized UUID */                                                \
        CDW1 |= 4                                                              \
        Return (Arg3)                                                          \
      }                                                                        \
    }                                                                          \
  }

Scope (\_SB_) {
  Name (PBMI, 0xABCD)   // PCI Bus Minimum
  Name (PBMA, 0xABCD)   // PCI Bus Maximum
  Name (PBOF, 1)        // PCI Bus Offset

  // pce0: GIC SPI 280 -> ACPI interrupt = 280 + 32 = 312
  PCIE_ROOT_COMPLEX (0, 312)
  // pce1: GIC SPI 266 -> ACPI interrupt = 266 + 32 = 298
  PCIE_ROOT_COMPLEX (1, 298)
}
