// SPDX-License-Identifier: BSD-2-Clause-Patent

#ifndef VITA_USB_POWER_H
#define VITA_USB_POWER_H

#define VITA_POWER_I2C_BUS    6
#define HUSB311_ALERT         0x10
#define HUSB311_CC_CHANGED    BIT0
#define HUSB311_ADDRESS       0x4E
#define HUSB311_ROLE_CTRL     0x1A
#define HUSB311_ROLE_RD       0x0A
#define HUSB311_ROLE_CC1      0x0D  // Rp on CC1, open CC2
#define HUSB311_ROLE_CC2      0x07
#define HUSB311_CC_STATUS     0x1D
#define HUSB311_CC_LOOKING    BIT5
#define HUSB311_CC_AS_SINK    BIT4
#define HUSB311_CC_RA         1
#define HUSB311_CC_RD         2
#define HUSB311_POWER_STATUS  0x1E
#define HUSB311_VBUS_PRESENT  BIT2
#define HUSB311_INITIALIZING  BIT6
#define HUSB311_MONITOR_READY (HUSB311_INITIALIZING | BIT3)
#define SGM41542_ADDRESS      0x3B
#define SGM41542_POWER        0x01
#define SGM41542_OTG_ENABLE   BIT5
#define SGM41542_KICK         BIT6
#define SGM41542_STATUS       0x08
#define SGM41542_BUS_STATE    (BIT7 | BIT6 | BIT5)
#define SGM41542_BUS_OTG      (BIT7 | BIT6 | BIT5)
#define SGM41542_BUS_NONE     0             // no input, or detection not done
#define SGM41542_BUS_DCP      (BIT6 | BIT5)
#define SGM41542_BUS_UNKNOWN  (BIT7 | BIT5)   // D+/D- open: a plain charger
#define SGM41542_BUS_NONSTD   (BIT7 | BIT6)   // Apple-style divider charger

#define HUSB311_TCPC_CTRL     0x19
#define HUSB311_PLUG_REVERSE  BIT0
#define HUSB311_POWER_CTRL    0x1C
#define HUSB311_BLEED_DISCHARGE BIT3  // TCPCI POWER_CONTROL: bleed VBUS down
#define HUSB311_ROLE_RP       0x05  // Default USB current, Rp on both pins
#define SGM41542_TIMER        0x05
#define SGM41542_WATCHDOG     (BIT5 | BIT4) // 160 s
#define SGM41542_VOLTAGE      0x06
#define SGM41542_BOOST_MASK   (BIT5 | BIT4)
#define SGM41542_BOOST_5V     BIT4
#define SGM41542_FAULT        0x09
#define SGM41542_WD_FAULT     BIT7
#define SGM41542_BOOST_FAULT  BIT6
#define SGM41542_INPUT_STATUS 0x0A
#define SGM41542_VBUS_GOOD    BIT7

// Charge settings for the Vita Pro cell, from its device tree: a 4.35 V
// 5000 mAh cell, 300 mA termination. Windows has no charger driver, so the
// firmware writes them; the chip's own defaults are 4.208 V and 2.04 A.
#define SGM41542_INPUT        0x00
#define SGM41542_IINDPM_MASK  (BIT4 | BIT3 | BIT2 | BIT1 | BIT0)  // 100 mA + 100 mA * n
#define SGM41542_IINDPM_1A5   14
#define SGM41542_IINDPM_2A    19
#define SGM41542_IINDPM_3A    29
#define SGM41542_ICHG         0x02
#define SGM41542_ICHG_MASK    (BIT5 | BIT4 | BIT3 | BIT2 | BIT1 | BIT0)  // 60 mA * n
#define SGM41542_ICHG_3A      50
#define SGM41542_TERM         0x03
#define SGM41542_ITERM_MASK   (BIT3 | BIT2 | BIT1 | BIT0)         // 60 mA + 60 mA * n
#define SGM41542_ITERM_300MA  4
#define SGM41542_VREG         0x04
#define SGM41542_VREG_MASK    (BIT7 | BIT6 | BIT5 | BIT4 | BIT3)
#define SGM41542_VREG_4V35    (0x0F << 3)                        // 4.352 V
#define SGM41542_IINDPM_500MA 4
#define SGM41542_OVP_MASK     (BIT7 | BIT6)   // in SGM41542_VOLTAGE
#define SGM41542_OVP_14V      (BIT7 | BIT6)   // 6.5 V by default: too low for a 9 V contract
// Type-C current the source advertises on CC, as the HUSB311 reports it
// while this end presents Rd.
#define HUSB311_SNK_DEFAULT   1
#define HUSB311_SNK_1A5       2
#define HUSB311_SNK_3A        3

#define HUSB311_ID            0x00
#define SGM41542_PART_ID      0x0B
#define SGM41542_PART_MASK    (BIT6 | BIT5 | BIT4 | BIT3)
#define SGM41542_PART_VALUE   (BIT6 | BIT5 | BIT3)

#endif
