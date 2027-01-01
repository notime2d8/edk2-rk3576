/** @file
 *  Anbernic RG Vita Pro platform hooks.
 *
 *  Copyright (c) 2021, Rockchip Limited.
 *  Copyright (c) 2023-2025, Mario Bălănică <mariobalanica02@gmail.com>
 *  Copyright (c) 2026, Jiaxing Hu <gahing@gahingwoo.com>
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 **/

#include <Library/DebugLib.h>
#include <Library/GpioLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/Rk3576PwmLib.h>
#include <Library/Rk3576Sai1Lib.h>
#include <Library/RockchipPlatformLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/I2cMaster.h>
#include <Protocol/RockchipDsiPanel.h>
#include <Protocol/RockchipI2cMasterProtocol.h>
#include <Soc.h>
#include <VarStoreData.h>
#include "UnusedClocks.h"

STATIC
VOID
ResetSdCard (
  VOID
  );

VOID
EFIAPI
SdmmcIoMux (
  VOID
  )
{
  /* The board uses GPIO0_B6 to enable its 3.3 V SD supply. */
  GpioPinWrite (0, GPIO_PIN_PB6, TRUE);
  GpioPinSetDirection (0, GPIO_PIN_PB6, GPIO_PIN_OUTPUT);
  GpioPinSetFunction (0, GPIO_PIN_PB6, 0);

  /* Back to 3.3 V signalling if Windows left the card at 1.8 V. */
  ResetSdCard ();

  MmioWrite32 (CRU_CLKGATE_CON (42), BIT16);
  MmioWrite32 (CRU_CLKGATE_CON (43), BIT17 | BIT18);

  GpioPinSetFunction (2, GPIO_PIN_PA0, 1);
  GpioPinSetFunction (2, GPIO_PIN_PA1, 1);
  GpioPinSetFunction (2, GPIO_PIN_PA2, 1);
  GpioPinSetFunction (2, GPIO_PIN_PA3, 1);
  GpioPinSetFunction (2, GPIO_PIN_PA4, 1);
  GpioPinSetFunction (2, GPIO_PIN_PA5, 1);
  GpioPinSetFunction (0, GPIO_PIN_PA7, 1);
  MicroSecondDelay (5000);
}

VOID
EFIAPI
SdhciEmmcIoMux (
  VOID
  )
{
  UINT32  Pin;

  // NVM bus clocks and the eMMC core, bus, block and timer clocks.
  MmioWrite32 (CRU_CLKGATE_CON (33), (BIT0 | BIT1 | BIT8 | BIT9 |
                                    BIT10 | BIT11 | BIT12) << 16);

  // GPIO1_A0..A7 are the data bus. GPIO1_B0..B3 are CMD, CLK, STRB and RSTN.
  for (Pin = GPIO_PIN_PA0; Pin <= GPIO_PIN_PB3; Pin++) {
    GpioPinSetFunction (1, Pin, 1);
  }
}

/*
 * Clocks, resets and pins of the internal eMMC for Windows' driver, as in the
 * vendor's device tree. The firmware itself never talks to it. The driver sets
 * the card clock (CRU_CLKSEL_CON (89)). Supplies and PD_NVM are on from the
 * start and nothing here switches them.
 */
STATIC
VOID
ConfigureEmmc (
  VOID
  )
{
  UINT32  Pin;

  // Card clock 24 MHz until the driver sets it, block clock 200 MHz.
  MmioWrite32 (CRU_CLKSEL_CON (89), (0xFF00U << 16) | BIT15);
  MmioWrite32 (CRU_CLKSEL_CON (90), (BIT0 | BIT1) << 16);

  // Data, CMD and CLK pull up. STRB and RSTN keep what they have.
  SdhciEmmcIoMux ();
  for (Pin = GPIO_PIN_PA0; Pin <= GPIO_PIN_PB1; Pin++) {
    GpioPinSetPull (1, Pin, GPIO_PIN_PULL_UP);
  }

  // Core, bus, AXI, block and timer resets: the loader may have used it.
  MmioWrite32 (CRU_SOFTRST_CON (33), ((0x1FU << 8) << 16) | (0x1FU << 8));
  MicroSecondDelay (10);
  MmioWrite32 (CRU_SOFTRST_CON (33), (0x1FU << 8) << 16);
}

/* TD4310 power, reset and video timing from the Linux Vita Pro panel driver. */
STATIC UINT8  mPanelInit[] = {
  // Test, December 1, 2026: the vendor (Android) DTS's panel-init-sequence,
  // Display On before Exit Sleep with 100 ms after each.  Before: 0x11 then
  // 0x29 with 50 ms each.
  0x05, 100, 1, 0x29,  // DCS Set Display On
  0x05, 100, 1, 0x11,  // DCS Exit Sleep Mode
};

STATIC
VOID
SetGpioOutput (
  IN UINT32   Bank,
  IN UINT32   Pin,
  IN BOOLEAN  Level
  )
{
  GpioPinWrite (Bank, Pin, Level);
  GpioPinSetDirection (Bank, Pin, GPIO_PIN_OUTPUT);
  GpioPinSetFunction (Bank, Pin, 0);
}

STATIC
VOID
ConfigureTf2 (
  VOID
  )
{
  UINT8  Pin;

  // TF2 shares TF1's card supply. Its separate I/O supply stays at 3.3 V.
  SetGpioOutput (0, GPIO_PIN_PB4, TRUE);

  // Select the 24 MHz parent and open the card and bus clocks.
  MmioWrite32 (CRU_CLKSEL_CON (104), (0xFFU << 16) | BIT7);
  MmioWrite32 (CRU_CLKGATE_CON (42), (BIT11 | BIT12) << 16);
  MmioWrite32 (CRU_SOFTRST_CON (42), (BIT11 | BIT12) << 16);

  // SDMMC1 M0: D0..D3, CMD, CLK.
  for (Pin = GPIO_PIN_PB4; Pin <= GPIO_PIN_PC1; Pin++) {
    GpioPinSetFunction (1, Pin, 2);
    GpioPinSetPull (1, Pin, GPIO_PIN_PULL_UP);
  }

  // Card detect, GPIO1_C3 (active low), stays on the controller's own
  // detect function: the dwcmshc driver reads card presence from CDETECT.
  // On its own, the controller's detect interrupt never reported a card put
  // in while Windows ran (December 4, 2026), so Tf2.asl also hands the pin to
  // Windows as a GpioInt for the change event, as Sdhc.asl does for TF1
  // (GPIO0_A7 stays sdmmc0_detn). Making it a plain GPIO, as Android's
  // cd-gpios does, left CDETECT reading "no card" even at boot.
  GpioPinSetFunction (1, GPIO_PIN_PC3, 2);
  GpioPinSetPull (1, GPIO_PIN_PC3, GPIO_PIN_PULL_UP);
}

STATIC
VOID
ConfigureGamepad (
  VOID
  )
{
  STATIC CONST UINT8  ExtraPins[] = { GPIO_PIN_PD3, GPIO_PIN_PD6, GPIO_PIN_PD7 };
  UINT8               Pin;
  UINTN               Index;

  // GPIO3_A7 through C4 are the menu, D-pad, face and shoulder inputs.
  for (Pin = GPIO_PIN_PA7; Pin <= GPIO_PIN_PC4; Pin++) {
    GpioPinSetFunction (3, Pin, 0);
    GpioPinSetDirection (3, Pin, GPIO_PIN_INPUT);
    GpioPinSetPull (3, Pin, GPIO_PIN_PULL_UP);
  }

  for (Index = 0; Index < ARRAY_SIZE (ExtraPins); Index++) {
    Pin = ExtraPins[Index];
    GpioPinSetFunction (3, Pin, 0);
    GpioPinSetDirection (3, Pin, GPIO_PIN_INPUT);
    GpioPinSetPull (3, Pin, GPIO_PIN_PULL_UP);
  }

  // SPI1 M2, using GPLL/6 and the dedicated CS0 pin.
  MmioWrite32 (CRU_CLKSEL_CON (71), (BIT0 | BIT1) << 16);
  MmioWrite32 (CRU_CLKGATE_CON (15), BIT14 << 16);
  MmioWrite32 (CRU_CLKGATE_CON (16), BIT3 << 16);
  for (Pin = GPIO_PIN_PC5; Pin <= GPIO_PIN_PD0; Pin++) {
    GpioPinSetFunction (3, Pin, 10);
  }

  SetGpioOutput (0, GPIO_PIN_PD3, TRUE); // Stick MCU enable.
}


#define RK806_CHIP_NAME_REG      0x5A
#define RK806_POWER_EN3          0x03
#define RK806_NLDO3_ON_VSEL      0x45
#define RK806_NLDO3_ENABLE       BIT2
#define RK806_NLDO3_WRITE_MASK   BIT6
#define RK806_NLDO3_TEST_SEL     0x1B // 500000 uV + 27 * 12500 uV

STATIC
EFI_I2C_MASTER_PROTOCOL *
FindRk806Bus (
  VOID
  )
{
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Index;
  EFI_I2C_MASTER_PROTOCOL       *Master;
  ROCKCHIP_I2C_MASTER_PROTOCOL  *Rockchip;

  if (EFI_ERROR (gBS->LocateHandleBuffer (
                        ByProtocol, &gRockchipI2cMasterProtocolGuid, NULL, &Count, &Handles
                        ))) {
    return NULL;
  }

  Master = NULL;
  for (Index = 0; Index < Count; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (
                          Handles[Index], &gRockchipI2cMasterProtocolGuid, (VOID **)&Rockchip
                          )) &&
        (Rockchip->Bus == FixedPcdGet8 (PcdRk806I2cBus)) &&
        !EFI_ERROR (gBS->HandleProtocol (
                          Handles[Index], &gEfiI2cMasterProtocolGuid, (VOID **)&Master
                          ))) {
      break;
    }
  }

  FreePool (Handles);
  return Master;
}

STATIC
BOOLEAN
ReadRk806 (
  IN  EFI_I2C_MASTER_PROTOCOL  *Master,
  IN  UINT8                    Register,
  OUT UINT8                    *Value,
  IN  UINTN                    Length
  )
{
  struct {
    UINTN                OperationCount;
    EFI_I2C_OPERATION    Operation[2];
  } Request = { 2, { { 0, 1, &Register }, { I2C_FLAG_READ, Length, Value } } };

  return !EFI_ERROR (Master->StartRequest (
                               Master, FixedPcdGet8 (PcdRk806I2cAddress),
                               (EFI_I2C_REQUEST_PACKET *)&Request, NULL, NULL
                               )) && (Request.Operation[1].LengthInBytes == Length);
}

STATIC
BOOLEAN
WriteRk806 (
  IN EFI_I2C_MASTER_PROTOCOL  *Master,
  IN UINT8                    Register,
  IN UINT8                    Value
  )
{
  UINT8                   Data[] = { Register, Value };
  EFI_I2C_REQUEST_PACKET  Request = { 1, { { 0, sizeof (Data), Data } } };

  return !EFI_ERROR (Master->StartRequest (
                               Master, FixedPcdGet8 (PcdRk806I2cAddress), &Request, NULL, NULL
                               )) && (Request.Operation[0].LengthInBytes == sizeof (Data));
}

//
// SD card pad supply and power, reset at every boot before UEFI touches the
// card (UEFI only uses it from BDS on).
//
// vccio_sd_s0 is RK806 PLDO5. With "SD card UHS-I" on, Windows switches it to
// 1.8 V during card start-up, and the card then stays in 1.8 V signalling
// until it loses power. Nothing in Windows cuts that power: GPIO0_B6 also
// feeds the second slot. So after a restart the card may still be at 1.8 V
// with PLDO5 still at 1.8 V. Here PLDO5 goes back to 3.3 V (while the card is
// still powered, as Linux does before a power-off), and only once that has
// been read back is the card power-cycled, so that UEFI and Windows find a
// fresh card at 3.3 V. If the PMIC can't be reached, nothing changes: a card
// left at 1.8 V with PLDO5 at 1.8 V still works, only without UHS.
//
#define RK806_PLDO5_ON_VSEL      0x52
#define RK806_PLDO_SEL_3V3       0xE0 // 500000 uV + 224 * 12500 uV
#define SD_POWER_OFF_US          100000
#define SD_POWER_ON_US           20000

STATIC EFI_EVENT  mSdResetEvent;
STATIC VOID       *mSdResetRegistration;
STATIC BOOLEAN    mSdResetDone;

STATIC
BOOLEAN
ResetSdCardPower (
  VOID
  )
{
  EFI_I2C_MASTER_PROTOCOL  *Master;
  UINT8                    Selector;
  UINT8                    Check;
  BOOLEAN                  Cycle;

  Master = FindRk806Bus ();
  if (Master == NULL) {
    return FALSE; // I2C1 not up yet; try again when it is
  }

  if (!ReadRk806 (Master, RK806_PLDO5_ON_VSEL, &Selector, 1)) {
    DEBUG ((DEBUG_ERROR, "Vita Pro SD: unable to read RK806 PLDO5, card left as it is\n"));
    return TRUE;
  }

  Cycle = (PcdGet8 (PcdSdUhs) != 0);
  if (Selector != RK806_PLDO_SEL_3V3) {
    if (!WriteRk806 (Master, RK806_PLDO5_ON_VSEL, RK806_PLDO_SEL_3V3) ||
        !ReadRk806 (Master, RK806_PLDO5_ON_VSEL, &Check, 1) ||
        (Check != RK806_PLDO_SEL_3V3))
    {
      WriteRk806 (Master, RK806_PLDO5_ON_VSEL, Selector);
      DEBUG ((DEBUG_ERROR, "Vita Pro SD: PLDO5 is 0x%02x and could not be set to 3.3 V, card left as it is\n", Selector));
      return TRUE;
    }

    Cycle = TRUE;
  }

  if (Cycle) {
    GpioPinWrite (0, GPIO_PIN_PB6, FALSE);
    MicroSecondDelay (SD_POWER_OFF_US);
    GpioPinWrite (0, GPIO_PIN_PB6, TRUE);
    MicroSecondDelay (SD_POWER_ON_US);
  }

  DEBUG ((
    DEBUG_INFO,
    "Vita Pro SD: PLDO5 was 0x%02x, now 3.3 V; card power %a\n",
    Selector,
    Cycle ? "cycled" : "left on"
    ));
  return TRUE;
}

STATIC
VOID
EFIAPI
OnRk806BusInstalled (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  if (!mSdResetDone && ResetSdCardPower ()) {
    mSdResetDone = TRUE;
    gBS->CloseEvent (Event);
  }
}

STATIC
VOID
ResetSdCard (
  VOID
  )
{
  EFI_STATUS  Status;

  if (mSdResetDone) {
    return;
  }

  if (ResetSdCardPower ()) {
    mSdResetDone = TRUE;
    return;
  }

  Status = gBS->CreateEvent (EVT_NOTIFY_SIGNAL, TPL_CALLBACK, OnRk806BusInstalled, NULL, &mSdResetEvent);
  if (!EFI_ERROR (Status)) {
    Status = gBS->RegisterProtocolNotify (&gRockchipI2cMasterProtocolGuid, mSdResetEvent, &mSdResetRegistration);
  }

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "Vita Pro SD: unable to wait for I2C1: %r\n", Status));
  }
}

/*
 * Rumble motor: PWM2 channel 7 on GPIO2_D7 (pwm2_ch7_m2, function 13), the
 * vendor DTS's pwm-vibrator ("pwms = <&pwm2_8ch_7 0 50000 0>": 50 us,
 * normal polarity). The channel is started here at 0 duty, so the motor is
 * off, and the gamepad driver (vitapad, Xbox mode) only writes DUTY and
 * commits it through the registers Gamepad.asl gives it. If the channel does
 * not start, the pin stays a low GPIO output: the motor stays off and the
 * driver finds the channel disabled and leaves it alone.
 */
STATIC
VOID
ConfigureRumble (
  VOID
  )
{
  EFI_STATUS  Status;

  SetGpioOutput (2, GPIO_PIN_PD7, FALSE);
  Status = Rk3576PwmStart (2, 7, 50000, 0, FALSE);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "Vita Pro: rumble PWM2 ch7 did not start: %r\n", Status));
    return;
  }

  GpioPinSetFunction (2, GPIO_PIN_PD7, 13);
}

#ifdef VITA_HDMI_NLDO3_TEST
STATIC
VOID
ConfigureHdmiRailForTest (
  VOID
  )
{
  EFI_I2C_MASTER_PROTOCOL  *Master;
  UINT8                    Chip[2];
  UINT8                    OriginalSelector;
  UINT8                    Power;
  UINT8                    Selector;
  BOOLEAN                  WasEnabled;

  Master = FindRk806Bus ();
  if ((Master == NULL) ||
      !ReadRk806 (Master, RK806_CHIP_NAME_REG, Chip, sizeof (Chip)) ||
      (Chip[0] != 0x80) || ((Chip[1] & 0xF0) != 0x60) ||
      !ReadRk806 (Master, RK806_NLDO3_ON_VSEL, &OriginalSelector, 1) ||
      !ReadRk806 (Master, RK806_POWER_EN3, &Power, 1)) {
    DEBUG ((DEBUG_ERROR, "Vita Pro HDMI: unable to identify RK806 or read NLDO3\n"));
    return;
  }

  WasEnabled = (Power & RK806_NLDO3_ENABLE) != 0;
  if ((OriginalSelector != RK806_NLDO3_TEST_SEL) &&
      (!WriteRk806 (Master, RK806_NLDO3_ON_VSEL, RK806_NLDO3_TEST_SEL) ||
       !ReadRk806 (Master, RK806_NLDO3_ON_VSEL, &Selector, 1) ||
       (Selector != RK806_NLDO3_TEST_SEL))) {
    WriteRk806 (Master, RK806_NLDO3_ON_VSEL, OriginalSelector);
    DEBUG ((DEBUG_ERROR, "Vita Pro HDMI: NLDO3 voltage readback failed\n"));
    return;
  }

  if (!WasEnabled &&
      (!WriteRk806 (Master, RK806_POWER_EN3, RK806_NLDO3_ENABLE | RK806_NLDO3_WRITE_MASK) ||
       !ReadRk806 (Master, RK806_POWER_EN3, &Power, 1) ||
       ((Power & RK806_NLDO3_ENABLE) == 0))) {
    WriteRk806 (Master, RK806_POWER_EN3, RK806_NLDO3_WRITE_MASK);
    if (OriginalSelector != RK806_NLDO3_TEST_SEL) {
      WriteRk806 (Master, RK806_NLDO3_ON_VSEL, OriginalSelector);
    }

    DEBUG ((DEBUG_ERROR, "Vita Pro HDMI: NLDO3 enable readback failed\n"));
    return;
  }

  MicroSecondDelay (1000);
  DEBUG ((DEBUG_INFO, "Vita Pro HDMI: RK806 NLDO3 enabled at 837500 uV (previous selector 0x%02x)\n",
          OriginalSelector));
}

#endif

VOID
EFIAPI
HdmiTxIomux (
  IN UINT32  Id
  )
{
  if (Id != 0) {
    return;
  }

#ifdef VITA_HDMI_NLDO3_TEST
  ConfigureHdmiRailForTest ();
#endif

  // RK3576 VOP, VP and VO0 clocks, including the VO0 power-domain handshake.
  MmioWrite32 (CRU_CLKGATE_CON (61), 0x3F0D0000);
  MmioWrite32 (CRU_CLKGATE_CON (62), 0x00030000);
  MmioWrite32 (CRU_CLKGATE_CON (63), 0x700B0000);
  MmioWrite32 (CRU_CLKGATE_CON (64), 0x03800000);

  // HDMI hot-plug detection, HDPTX APB and the PHY's PMU root clock.
  MmioWrite32 (PMU1CRU_BASE + 0x800, BIT1 << 16);
  MmioWrite32 (PMU1CRU_BASE + 0x804, BIT13 << 16);
  MmioWrite32 (PMU1CRU_BASE + 0x814, BIT0 << 16);

  // Enable HDPTX analog bias and bandgap before releasing the transmitter.
  MmioWrite32 (0x26032000, ((BIT6 | BIT5) << 16) | (BIT6 | BIT5));
  MicroSecondDelay (100);
  MmioWrite32 (CRU_SOFTRST_CON (64), BIT9 << 16);
  MmioWrite32 (CRU_SOFTRST_CON (75), BIT1 << 16);
  MmioWrite32 (PMU1CRU_BASE + 0xA04, BIT13 << 16);
  MicroSecondDelay (5000);
}

//
// RTL8852BE power sequencing (vcc_wifi on GPIO1_D2, WL_EN on GPIO0_C6).
//
#define WLAN_POWER_OFF_US      300000
#define WLAN_SUPPLY_SETTLE_US  50000
#define WLAN_ENABLE_SETTLE_US  50000

VOID
EFIAPI
PcieIoInit (
  UINT32  Segment
  )
{
  BOOLEAN  Powered;

  if (Segment == 0) {
    Powered = GpioPinReadActual (1, GPIO_PIN_PD2);
    SetGpioOutput (2, GPIO_PIN_PB4, FALSE); // Hold PERST# low.
    SetGpioOutput (0, GPIO_PIN_PC6, FALSE); // WLAN enable.
    SetGpioOutput (1, GPIO_PIN_PD2, FALSE); // WLAN 3.3 V.

    //
    // A restart from Windows leaves the RTL8852BE powered and running: nothing
    // turns vcc_wifi off before the reset. Switching the supply off and
    // straight back on in PciePowerEn doesn't let it collapse, so the radio
    // never really resets and may not train a link. Keep it off long enough to
    // discharge, as a cold boot does. There the supply is still off.
    //
    if (Powered) {
      MicroSecondDelay (WLAN_POWER_OFF_US);
    }

    DEBUG ((DEBUG_INFO, "Vita Pro WLAN: supply was %a\n", Powered ? "on" : "off"));
  }
}

VOID
EFIAPI
PciePowerEn (
  UINT32   Segment,
  BOOLEAN  Enable
  )
{
  if (Segment == 0) {
    if (Enable) {
      GpioPinWrite (1, GPIO_PIN_PD2, TRUE);
      MicroSecondDelay (WLAN_SUPPLY_SETTLE_US);
      GpioPinWrite (0, GPIO_PIN_PC6, TRUE);
      MicroSecondDelay (WLAN_ENABLE_SETTLE_US);
    } else {
      GpioPinWrite (0, GPIO_PIN_PC6, FALSE);
      GpioPinWrite (1, GPIO_PIN_PD2, FALSE);
    }
  }
}

VOID
EFIAPI
PciePeReset (
  UINT32   Segment,
  BOOLEAN  Enable
  )
{
  if (Segment == 0) {
    GpioPinWrite (2, GPIO_PIN_PB4, !Enable);
  }
}

STATIC
EFI_STATUS
EFIAPI
PreparePanel (
  IN ROCKCHIP_DSI_PANEL_PROTOCOL  *Panel
  )
{
  EFI_STATUS  Status;
  UINT32      Percent;

  SetGpioOutput (0, GPIO_PIN_PB0, TRUE);   // LCD VDD
  SetGpioOutput (0, GPIO_PIN_PD0, FALSE);  // Touch reset, active low
  SetGpioOutput (0, GPIO_PIN_PB1, TRUE);   // LCD enable
  // Test, December 1, 2026: the vendor DTS's delays (prepare 50 ms, reset
  // 10 ms, init 50 ms).  Before: 120, 10, 220 ms.
  MicroSecondDelay (50000);
  SetGpioOutput (0, GPIO_PIN_PB5, FALSE);  // active-low reset
  MicroSecondDelay (10000);
  GpioPinWrite (0, GPIO_PIN_PB5, TRUE);
  MicroSecondDelay (50000);
  GpioPinWrite (0, GPIO_PIN_PD0, TRUE);

  // PWM1 channel 3, GPIO2_C4 function 13, 25 us period in the Vita Pro DTS.
  Percent = MIN (MAX (PcdGet8 (PcdDisplayBrightness), 10), 100);
  Status  = Rk3576PwmStart (1, 3, 25000, 250 * Percent, FALSE);
  if (EFI_ERROR (Status)) {
    SetGpioOutput (2, GPIO_PIN_PC4, TRUE);
    Panel->BacklightPercent = 0;
  } else {
    GpioPinSetFunction (2, GPIO_PIN_PC4, 13);
    Panel->BacklightPercent = (UINT8)Percent;
  }
  return EFI_SUCCESS;
}

STATIC ROCKCHIP_DSI_PANEL_PROTOCOL  mPanel = {
  .DsiId              = 0,
  .DsiLanes           = 4,
  .DsiFlags           = MIPI_DSI_MODE_VIDEO | MIPI_DSI_MODE_VIDEO_BURST |
                        MIPI_DSI_MODE_LPM | MIPI_DSI_MODE_EOT_PACKET,   // no MIPI_DSI_CLOCK_NON_CONTINUOUS,
                                                                        // as the vendor DTS: Android runs
                                                                        // the link with a continuous clock
                                                                        // (PHY_CLK_CFG 0x600 read on the
                                                                        // handheld, December 1, 2026)
  .DsiFormat          = MIPI_DSI_FMT_RGB888,
  .InitSequence       = mPanelInit,
  .InitSequenceLength = sizeof (mPanelInit),
  .NativeMode         = {
    .OscFreq     = 140020,
    .HActive     = 1080,
    .HFrontPorch = 50,
    .HSync       = 4,
    .HBackPorch  = 50,
    .VActive     = 1920,
    .VFrontPorch = 15,
    .VSync       = 4,
    .VBackPorch  = 32,
  },
  .Prepare            = PreparePanel,
  .Rotation           = 270,
  .ReadPanelId        = FALSE,  // TRUE: ID reads into PanelIdRecord (2026-12-10: DA-DC = DD DD 10)
};

/*
 * Bluetooth UART (UART6 M1) and the RTL8852BS control lines, for the
 * Windows rtkh5bt driver (AcpiTables/Bluetooth.asl). From the vendor device
 * tree: uart6m1 TX GPIO2 PD2, RX PD3, RTS PD4, CTS PD5 (function 9);
 * BT_REG_ON GPIO2 PB6, BT_WAKE GPIO2 PB5, HOST_WAKE GPIO2 PC1.
 *
 * sclk_uart6 from xin24m, divider 0: 24 MHz gives 115200 with divisor 13
 * (0.16 % off, the controller's boot speed) and 1500000 with divisor 1
 * (the speed rtl8852bs_config asks for). The same CRU writes as the
 * TaishanPi 3M's Tspi3mBluetooth.c and the Vita Pro's BluetoothProbe.
 *
 *   CLKSEL_CON65  [10:8] sclk_uart6 source = 3 (xin24m), [7:0] div 0
 *   GATE_CON13    bit 15  pclk_uart6       GATE_CON15    bit 2  sclk_uart6
 *   SOFTRST_CON13 bit 15  SRST_P_UART6     SOFTRST_CON15 bit 2  SRST_S_UART6
 *
 * The radio is left off (both lines low); the driver power-cycles it.
 */
STATIC
VOID
BluetoothIoInit (
  VOID
  )
{
  MmioWrite32 (CRU_CLKSEL_CON (65), (0x7FFU << 16) | (3U << 8));
  MmioWrite32 (CRU_CLKGATE_CON (13), BIT15 << 16);
  MmioWrite32 (CRU_CLKGATE_CON (15), BIT2 << 16);
  MmioWrite32 (CRU_SOFTRST_CON (13), BIT15 << 16);
  MmioWrite32 (CRU_SOFTRST_CON (15), BIT2 << 16);

  GpioPinSetFunction (2, GPIO_PIN_PD2, 9);
  GpioPinSetFunction (2, GPIO_PIN_PD3, 9);
  GpioPinSetFunction (2, GPIO_PIN_PD4, 9);
  GpioPinSetFunction (2, GPIO_PIN_PD5, 9);
  GpioPinSetPull (2, GPIO_PIN_PD2, GPIO_PIN_PULL_UP);
  GpioPinSetPull (2, GPIO_PIN_PD3, GPIO_PIN_PULL_UP);
  GpioPinSetPull (2, GPIO_PIN_PD4, GPIO_PIN_PULL_NONE);
  GpioPinSetPull (2, GPIO_PIN_PD5, GPIO_PIN_PULL_NONE);

  SetGpioOutput (2, GPIO_PIN_PB6, FALSE);   // BT_REG_ON
  SetGpioOutput (2, GPIO_PIN_PB5, FALSE);   // BT_WAKE
  GpioPinSetPull (2, GPIO_PIN_PB6, GPIO_PIN_PULL_NONE);
  GpioPinSetPull (2, GPIO_PIN_PB5, GPIO_PIN_PULL_NONE);

  GpioPinSetFunction (2, GPIO_PIN_PC1, 0);  // HOST_WAKE, unused by the driver
  GpioPinSetDirection (2, GPIO_PIN_PC1, GPIO_PIN_INPUT);
  GpioPinSetPull (2, GPIO_PIN_PC1, GPIO_PIN_PULL_UP);
}

STATIC
VOID
EFIAPI
TouchResetDone (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  GpioPinWrite (0, GPIO_PIN_PD0, TRUE);
  gBS->CloseEvent (Event);
}

VOID
EFIAPI
PlatformEarlyInit (
  VOID
  )
{
  EFI_HANDLE  Handle;
  EFI_STATUS  Status;
  EFI_EVENT   Event;

  /* Change the SPL's amber indicator to green once EDK2 reaches DXE. */
  MmioWrite32 (CRU_CLKGATE_CON (18), BIT19 | BIT20);
  SetGpioOutput (3, GPIO_PIN_PA4, FALSE);
  SetGpioOutput (3, GPIO_PIN_PA5, TRUE);
  SetGpioOutput (3, GPIO_PIN_PA6, FALSE);

  VitaGateUnusedClocksAtExit ();

  ConfigureTf2 ();
  ConfigureEmmc ();
  ConfigureGamepad ();
  ConfigureRumble ();
  BluetoothIoInit ();
  I2cIomux (0);
  I2cIomux (2);

  // Touch shares the LCD supply. Power it even when HDMI skips PreparePanel.
  SetGpioOutput (0, GPIO_PIN_PD0, FALSE);
  // Its reset ends 120 ms later, while the start goes on.
  SetGpioOutput (0, GPIO_PIN_PB0, TRUE);
  Status = gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, TouchResetDone, NULL, &Event);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (Event, TimerRelative, EFI_TIMER_PERIOD_MILLISECONDS (120));
  }

  if (EFI_ERROR (Status)) {
    MicroSecondDelay (120000);
    GpioPinWrite (0, GPIO_PIN_PD0, TRUE);
  }

  // The touch controller's attention line, GPIO0_C5, active low with a
  // pull-up (touch_gpio in rk3576-rg-vita-pro.dts). Touch.asl gives it to
  // the Windows driver as an interrupt.
  GpioPinSetFunction (0, GPIO_PIN_PC5, 0);
  GpioPinSetDirection (0, GPIO_PIN_PC5, GPIO_PIN_INPUT);
  GpioPinSetPull (0, GPIO_PIN_PC5, GPIO_PIN_PULL_UP);

  // RK806 INT is active low on GPIO0_A6. The Windows driver programs
  // and acknowledges the PMIC interrupt over I2C1.
  GpioPinSetFunction (0, GPIO_PIN_PA6, 0);
  GpioPinSetDirection (0, GPIO_PIN_PA6, GPIO_PIN_INPUT);
  GpioPinSetPull (0, GPIO_PIN_PA6, GPIO_PIN_PULL_UP);

  GpioPinSetFunction (3, GPIO_PIN_PD1, 0);
  GpioPinSetFunction (3, GPIO_PIN_PD2, 0);
  GpioPinSetDirection (3, GPIO_PIN_PD1, GPIO_PIN_INPUT);
  GpioPinSetDirection (3, GPIO_PIN_PD2, GPIO_PIN_INPUT);
  GpioPinSetPull (3, GPIO_PIN_PD1, GPIO_PIN_PULL_UP);
  GpioPinSetPull (3, GPIO_PIN_PD2, GPIO_PIN_PULL_UP);

  if (FixedPcdGetBool (PcdAnalogAudioPreset)) {
    Rk3576Sai1Init ();
    GpioPinSetFunction (4, GPIO_PIN_PA4, 0);
    GpioPinSetDirection (4, GPIO_PIN_PA4, GPIO_PIN_INPUT);
    GpioPinSetPull (4, GPIO_PIN_PA4, GPIO_PIN_PULL_UP);
    SetGpioOutput (0, GPIO_PIN_PC3, FALSE); // Keep the headphone amp off until the codec driver starts.
  }

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gRockchipDsiPanelProtocolGuid,
                  &mPanel,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "Vita Pro: unable to register the LCD panel: %r\n", Status));
  }
}

CONST EFI_GUID *
EFIAPI
PlatformGetDtbFileGuid (
  IN UINT32  CompatMode
  )
{
  STATIC CONST EFI_GUID  MainlineDtb = {
    0x75905180, 0xb33f, 0x4c76, { 0x83, 0x15, 0xbd, 0xa5, 0xd6, 0x50, 0x91, 0x8c }
  };

  return CompatMode == FDT_COMPAT_MODE_MAINLINE ? &MainlineDtb : NULL;
}

EFI_STATUS
EFIAPI
PlatformSdioWifiInit (
  VOID
  )
{
  return EFI_UNSUPPORTED;
}

CONST PIN40_CONFIG *
EFIAPI
PlatformGetPin40Config (
  VOID
  )
{
  return NULL;
}

VOID
EFIAPI
PlatformInitLeds (
  VOID
  )
{
}

VOID
EFIAPI
PlatformSetStatusLed (
  IN BOOLEAN  Enable
  )
{
}

VOID
EFIAPI
PwmFanIoSetup (
  VOID
  )
{
}

VOID
EFIAPI
PwmFanSetSpeed (
  IN UINT32  Percentage
  )
{
}
