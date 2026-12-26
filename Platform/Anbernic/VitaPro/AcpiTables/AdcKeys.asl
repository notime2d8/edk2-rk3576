// SPDX-License-Identifier: BSD-2-Clause-Patent

// Headset buttons on the mic line, channel 3: Play/Pause, Volume up, Volume down. The driver picks the level
// closest to the reading, or none when the key-up level is closer. Levels from the Linux tree
// (rk3576-rg-vita-pro.dts), measured with a CTIA headset: play 15-85 mV (a light press 115-138), volume up
// 143-158 mV, volume down 325-390 mV, idle with a headset in ~1250 mV. Measured here with no headset: 1481 mV.
// The updated driver also reads HOME on channel 1.
#define BOARD_SARADC_KEYS_CHANNEL   3
#define BOARD_SARADC_KEYS_KEYUP_UV  1300000
#define BOARD_SARADC_KEYS_PRESS_UV  70000, 150000, 350000
#define BOARD_SARADC_KEYS_CODE      164, 115, 114 // KEY_PLAYPAUSE, KEY_VOLUMEUP, KEY_VOLUMEDOWN
#define BOARD_SARADC_AUX_CHANNEL    1
#define BOARD_SARADC_AUX_KEYUP_UV   1800000
#define BOARD_SARADC_AUX_PRESS_UV   1750
#define BOARD_SARADC_AUX_HID_USAGE  0x000C0223 // Consumer AC Home.
#define BOARD_SARADC_POLL_MS        25

DefinitionBlock ("AdcKeys.aml", "SSDT", 2, "RKCP  ", "RKSARADC", 1)
{
  Scope (\_SB) {
    include ("Saradc.asl")
  }
}
