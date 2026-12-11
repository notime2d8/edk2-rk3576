/** @file
*  DWC3 XHCI controller #0 in host mode.
*
*  Copyright (c) 2023, Mario Bălănică <mariobalanica02@gmail.com>
*
*  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "AcpiTables.h"

Device (XHC0) {
    Name (_HID, "PNP0D10")
    Name (_UID, Zero)
    Name (_CCA, Zero)

#ifdef XHC0_REQUIRE_U3_PHY
    // The Vita Pro only hands this controller to the OS once the PHY has
    // locked. Windows rejects DRD0's zero-count SuperSpeed capability.
    OperationRegion (UGRF, SystemMemory, 0x2601E030, 4)
    Field (UGRF, DWordAcc, NoLock, Preserve) {
        PORT, 16
    }
    Method (_STA, 0, Serialized) {
        If (PORT == 0x1100) {
            Return (0x0F)
        }
        Return (Zero)
    }
#endif

    Method (_CRS, 0x0, Serialized) {
        Name (RBUF, ResourceTemplate() {
            Memory32Fixed (ReadWrite, 0x23000000, 0x400000)
            Interrupt (ResourceConsumer, Level, ActiveHigh, Exclusive) { 293 }
        })
        Return (RBUF)
    }   
}
