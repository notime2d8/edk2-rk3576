// SPDX-License-Identifier: BSD-2-Clause-Patent

// PLAY is on channel 3. The updated driver also reads HOME on channel 1.
#define BOARD_SARADC_KEYS_CHANNEL   3
#define BOARD_SARADC_KEYS_KEYUP_UV  1300000
#define BOARD_SARADC_KEYS_PRESS_UV  1750
#define BOARD_SARADC_KEYS_CODE      164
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
