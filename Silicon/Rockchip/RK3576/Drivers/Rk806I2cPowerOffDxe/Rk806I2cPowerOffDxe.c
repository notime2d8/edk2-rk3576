/** @file
 *
 *  Power the board off through an RK806 PMIC on I2C.
 *
 *  A shutdown ends in PSCI SYSTEM_OFF.  TF-A answers it by driving
 *  GPIO0_A3 (PWR_CTRL1) high, which powers the board off only if the RK806
 *  was told beforehand that its PWRCTRL1 pin means "power off".  Linux's
 *  RK806 driver does that, or sets the PMIC's DEV_OFF bit itself; Windows
 *  has no PMIC driver, and on a board whose RK806 sits on I2C the firmware
 *  never talked to it.  So a shutdown from Windows or the UEFI Shell
 *  stopped the system and left it powered, with the last frame on screen.
 *
 *  Telling the PMIC at boot is not an option: GPIO0_A3 comes out of reset
 *  pulled up and the PMIC keeps its settings across a SoC reset, so the
 *  next reboot would power the board off.  This driver instead wraps
 *  gRT->ResetSystem and, for a shutdown only, sets DEV_OFF (SYS_CFG3 bit 0)
 *  over I2C at that moment, the way mainline Linux powers an RK806 off.  It
 *  runs at boot time (UEFI Shell "reset -s") and at runtime (an OS calling
 *  ResetSystem); the I2C bus is declared runtime in I2cDxe, which maps its
 *  registers for the OS and programs its clock divider and pins at boot.
 *  If the write fails, the original ResetSystem runs as before.
 *
 *  Windows on Arm does not go through ResetSystem: with PSCI in the FADT it
 *  calls SYSTEM_OFF itself, so its shutdown froze on the last frame while
 *  "Shut Down" in the firmware's menu worked.  For that path the PMIC has
 *  to act on PWR_CTRL1 after all.  So at ExitBootServices, and only then,
 *  GPIO0_A3 is made a GPIO driven low and PWRCTRL1 is set to power off;
 *  TF-A's SYSTEM_OFF then raises the pin and the PMIC cuts power.  At every
 *  boot the driver puts PWRCTRL1 back to "null" first thing and logs how it
 *  found the pin, which tells whether a warm reset (PSCI SYSTEM_RESET, a
 *  CRU global reset) keeps GPIO0_A3 low.  If it does not, a restart from
 *  the OS becomes a power-off; the next power-on is a cold start with the
 *  PMIC back at its defaults.
 *
 *  On a board that sets PcdRk806RestartOnReset, a restart an OS asks for
 *  through ResetSystem (cold or warm, after ExitBootServices) is made by the
 *  PMIC instead of by the SoC alone: PWRCTRL1 goes back to "null" first, so
 *  that GPIO0_A3 floating high while the SoC resets cannot be taken for a
 *  power-off request, then RST_FUN = 0 ("restart PMU") and DEV_RST, as the
 *  losrock BSP kernel does for "rockchip,restart-via-pmic".  Every rail goes
 *  down and comes back in the PMIC's power-on sequence, so the SD card, the
 *  DDR and the PCIe module start as on a cold boot.  Each transfer is tried
 *  five times; if one still fails, or the PMIC does not act within 500 ms,
 *  the original ResetSystem runs as before.  It is not done before
 *  ExitBootServices: the firmware's own resets go through the reset
 *  notifications first (the NV store dump), and this wrapper sits in front
 *  of them.  It is not done for a
 *  platform-specific reset either: the MaskROM request is a PMU register
 *  that a power cycle clears.  It only helps if the OS restarts through
 *  ResetSystem; one that calls PSCI SYSTEM_RESET itself never gets here
 *  (Rk806BootRecord's ON_SOURCE shows which it was).
 *
 *  What that entry check found is also kept in the volatile variable
 *  Rk806BootRecord (boot-services and runtime access), with SYS_CFG3 (RST_FUN
 *  in bits 7:6: what the PMIC does when the SoC's reset output pulls its
 *  RESETB) and the PMIC's ON_SOURCE and OFF_SOURCE: why it last switched on
 *  and off.  Read from the OS after a restart, it tells whether that restart
 *  went through the PMIC (rails cycled) or left it alone, and after a restart
 *  that did not come back, whether the PMIC had switched the board off.
 *
 *  With "Power button" on in setup (PcdAcpiPwrKey) this driver also
 *  gets the PMIC's interrupt ready for woa-rk3576 rk806pwrkey
 *  (AcpiTables/PwrKey.asl): at boot GPIO0_A6, the PMIC INT line on every
 *  RK3576 board here, becomes a GPIO input with its pull-up (mainline
 *  rk3576-pinctrl.dtsi pmic_pins: pull_up; the Windows GPIO driver sets no
 *  pin function or pull), and at ExitBootServices the PMIC's interrupt is
 *  made active low (GPIO_INT_CONFIG bit 1 = 0, as mainline rk8xx-core.c
 *  rk806_pre_init_reg) with everything but PWRON_FALL and PWRON_RISE masked
 *  and whatever is pending cleared, so that a stale event (the power-on
 *  itself, VDC_RISE) does not hold the line low before the driver starts.
 *
 *  After an overheat.  The hardware thermal shutdown the firmware arms
 *  (Rk3576TsadcLib, 120 C by default) is a reset of the chip, not a power
 *  cut, so the board came straight back up and started the OS again on a
 *  chip that was still that hot.  CRU_GLBRST_ST_NCLR says when the reset
 *  was the TSADC's (bits 2 and 3; it survives a reset of the chip and reads
 *  0 after a power cycle).  When it does, and the board arms that shutdown
 *  (PcdTsadcEnable and PcdTsadcTshutEnable), this driver clears the two
 *  bits and says so in Rk806BootRecord (RK806_RECORD_OVERHEAT).  The boot
 *  manager (PlatformBootManagerLib, PlatformOverheatNotice) reads that once
 *  the screen is up, says on it what happened and switches the board off
 *  through ResetSystem, which ends in DEV_OFF here; no OS is started.  The
 *  power key starts the board again once it has cooled.  Should the boot
 *  manager not get that far, a timer here switches the board off 45 s
 *  after entry.  The bits are cleared first so that, if the PMIC does not
 *  act, a later restart is not taken for another overheat.
 *
 *  Why the board last went down: before anything else touches the PMIC,
 *  the driver reads the registers that can say why it powered up or off
 *  (SYS_STS, SYS_CFG0, SYS_CFG1, SYS_CFG3, the PMIC's own watchdog
 *  WDT_CFG, ON_SOURCE, OFF_SOURCE, INT_STS0, INT_STS1; field names from the
 *  vendor kernel's rk806-core.c) and CRU_GLBRST_ST_NCLR, logs them raw and
 *  publishes them at ReadyToBoot as the volatile RkPowerEvent variable
 *  (RK806_POWER_EVENT below), so an OS can read them without a serial
 *  cable.  The PMIC survives a SoC reset and the TaishanPi 3M's watchdog
 *  power cycle, which the CRU record does not.  The ON_SOURCE and
 *  OFF_SOURCE bit meanings are not in any document we have, so they are
 *  not decoded; the values are for comparing an unexplained reset against
 *  known ones (power button, Restart, watchdog, power cut).  INT_STS0/1
 *  are then cleared (W1C, as Rk806PwrKeyArm does), so that the next boot
 *  sees only what happened during this one.
 *
 *  Copyright (c) 2026, Jiaxing Hu <gahing@gahingwoo.com>
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <Uefi.h>
#include <Guid/EventGroup.h>
#include <Protocol/PlatformSpecificResetHandler.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

//
// Rockchip I2C controller (the same block I2cDxe drives).
//
#define I2C_CON         0x000
#define I2C_CON_EN      BIT0
#define I2C_CON_MOD(m)  ((m) << 1)
#define I2C_CON_START   BIT3
#define I2C_CON_STOP    BIT4
#define I2C_CON_LASTACK BIT5
#define I2C_CON_CFG     0xFF00      // SDA/start/stop timing set by I2cDxe
#define I2C_MODE_TX     0
#define I2C_MODE_TRX    1
#define I2C_MRXADDR     0x008
#define I2C_MRXRADDR    0x00C
#define I2C_MTXCNT      0x010
#define I2C_MRXCNT      0x014
#define I2C_IEN         0x018
#define I2C_IPD         0x01C
#define I2C_IPD_MBTF    BIT2
#define I2C_IPD_MBRF    BIT3
#define I2C_IPD_START   BIT4
#define I2C_IPD_STOP    BIT5
#define I2C_IPD_NAK     BIT6
#define I2C_IPD_ALL     0x7F
#define I2C_TXDATA0     0x100
#define I2C_RXDATA0     0x200
#define I2C_TIMEOUT_US  100000
#define RESET_I2C_TRIES 5

//
// RK806 registers (include/linux/mfd/rk808.h).
//
#define RK806_CHIP_NAME      0x5A
#define RK806_CHIP_VER       0x5B
#define RK806_SYS_STS        0x5D
#define RK806_SYS_CFG0       0x5E
#define RK806_SYS_CFG1       0x5F
#define RK806_SLEEP_CONFIG0  0x62
#define RK806_SYS_CFG3       0x72
#define RK806_WDT_CFG        0x73   // WDT_CLR [4], WDT_EN [3], WDT_SET [3:0] (rk806-core.c)
#define RK806_ON_SOURCE      0x74
#define RK806_OFF_SOURCE     0x75
#define RK806_DEV_OFF        BIT0
#define RK806_DEV_RST        BIT5
#define RK806_RST_FUN        (BIT7 | BIT6)   // 0 = restart the PMU
#define RK806_PWRCTRL1_FUN   0x07
#define RK806_FUN_NULL       0
#define RK806_FUN_POWOFF     2
#define RK806_INT_STS0       0x77
#define RK806_INT_MSK0       0x78
#define RK806_INT_STS1       0x79
#define RK806_INT_MSK1       0x7A
#define RK806_GPIO_INT_CONFIG 0x7B
#define RK806_INT_POL_H      BIT1
#define RK806_PWRON_EVENTS   (BIT0 | BIT1)   // PWRON_FALL, PWRON_RISE

//
// GPIO0_A3 = PWR_CTRL1 (RK3576 TRM, PMU0_IOC_GPIO0A_IOMUX_SEL_L), the pin
// TF-A raises for SYSTEM_OFF (plat/rockchip/rk3576/drivers/pmu/pmu.c).
//
#define PMU0_IOC_GPIO0A_IOMUX_SEL_L  0x26040000
#define GPIO0_BASE                   0x27320000
#define GPIO_SWPORT_DR_L             0x0000
#define GPIO_SWPORT_DDR_L            0x0008
#define GPIO_EXT_PORT                0x0070
#define GPIO0_A3                     BIT3
#define PMU0_IOC_GPIO0A_IOMUX_SEL_H  0x26040004   // GPIO0_A4..A7, 4 bits each
#define PMU0_IOC_GPIO0A_PULL         0x26040020   // RK3576_PULL_GPIO0_AL_OFFSET
#define GPIO0_A6                     BIT6

//
// CRU_GLBRST_ST_NCLR (RK3576 TRM, CRU 0x0C14): which global reset happened,
// not cleared by a reset of the chip; lost in a PMIC power cycle.
//
#define CRU_GLBRST_ST_NCLR   0x27200C14
#define GLBRST_TSADC         (BIT2 | BIT3)  // the first and second reset by the TSADC (TSHUT)

//
// The RkPowerEvent variable: volatile, boot service and runtime access.
// A new field means a new version.
//
#define RK806_POWER_EVENT_NAME       L"RkPowerEvent"
#define RK806_POWER_EVENT_SIGNATURE  SIGNATURE_32 ('R', 'K', 'P', 'E')
#define RK806_POWER_EVENT_VERSION    1
#define RK806_POWER_EVENT_VALID      BIT0   // the PMIC answered every read

#pragma pack(1)
typedef struct {
  UINT32    Signature;       // 'RKPE'
  UINT16    Version;         // 1
  UINT16    Size;            // sizeof (RK806_POWER_EVENT)
  UINT32    GlbRstStNclr;    // CRU_GLBRST_ST_NCLR as this driver found it
  UINT8     Flags;           // RK806_POWER_EVENT_*
  UINT8     SysSts;          // RK806 0x5D
  UINT8     SysCfg0;         // RK806 0x5E
  UINT8     SysCfg1;         // RK806 0x5F
  UINT8     SysCfg3;         // RK806 0x72
  UINT8     WdtCfg;          // RK806 0x73
  UINT8     OnSource;        // RK806 0x74
  UINT8     OffSource;       // RK806 0x75
  UINT8     IntSts0;         // RK806 0x77, before this boot clears it
  UINT8     IntSts1;         // RK806 0x79, before this boot clears it
  UINT16    Reserved;
} RK806_POWER_EVENT;
#pragma pack()

STATIC EFI_GUID  mRk806PowerEventGuid = {
  0x6954c8b6, 0x778f, 0x4603, { 0xae, 0xea, 0xcc, 0xaf, 0x87, 0xd9, 0x7d, 0xb0 }
};

STATIC RK806_POWER_EVENT  mPowerEvent;

STATIC UINTN             mI2cBase;
STATIC UINT8             mAddress;
STATIC EFI_RESET_SYSTEM  mOriginalResetSystem;
STATIC BOOLEAN           mBootShutdown;           // Rk806BootShutdown is registered
STATIC EFI_EVENT         mVirtualAddressChangeEvent;
STATIC EFI_EVENT         mExitBootServicesEvent;
STATIC BOOLEAN           mPwrKey;
STATIC BOOLEAN           mOverheat;
STATIC EFI_EVENT         mOverheatEvent;
STATIC UINT8             mSleep0;        // SLEEP_CONFIG0 as armed at ExitBootServices
STATIC BOOLEAN           mSleep0Valid;

#define OVERHEAT_OFF_100NS  (45ULL * 10000000ULL)

//
// Rk806BootRecord {c5f2121d-b3c8-45fe-95ab-6eea141e457f}: how this boot
// found the PMIC and GPIO0_A3, before anything here wrote to either.
//
#define RK806_RECORD_NAME       L"Rk806BootRecord"
#define RK806_RECORD_SIGNATURE  SIGNATURE_32 ('R', '8', '0', '6')

#define RK806_RECORD_PMIC_OK     BIT0   // SLEEP_CONFIG0 was read
#define RK806_RECORD_ARMED       BIT1   // PWRCTRL1 was still "power off": the reset left the PMIC's registers alone
#define RK806_RECORD_PIN_GPIO    BIT2   // GPIO0_A3 mux was GPIO
#define RK806_RECORD_PIN_OUT     BIT3   // GPIO0_A3 was an output
#define RK806_RECORD_PIN_DR      BIT4   // GPIO0_A3 output register was high
#define RK806_RECORD_PIN_LEVEL   BIT5   // GPIO0_A3 read high
#define RK806_RECORD_SOURCES_OK  BIT6   // SYS_CFG3, ON_SOURCE and OFF_SOURCE were read
#define RK806_RECORD_OVERHEAT    BIT7   // the last reset was the thermal shutdown: show the notice and switch off

#pragma pack (1)
typedef struct {
  UINT32    Signature;
  UINT8     Flags;          // RK806_RECORD_*
  UINT8     SleepConfig0;   // 0x62 at entry
  UINT8     SysCfg3;        // 0x72 at entry
  UINT8     OnSource;       // 0x74 at entry
  UINT8     OffSource;      // 0x75 at entry
  UINT8     Reserved[3];
} RK806_BOOT_RECORD;
#pragma pack ()

STATIC EFI_GUID  mRk806RecordGuid = {
  0xc5f2121d, 0xb3c8, 0x45fe, { 0x95, 0xab, 0x6e, 0xea, 0x14, 0x1e, 0x45, 0x7f }
};

STATIC
EFI_STATUS
I2cWaitFor (
  IN UINT32  Bits
  )
{
  UINTN   Timeout;
  UINT32  Ipd;

  for (Timeout = 0; Timeout < I2C_TIMEOUT_US; Timeout++) {
    Ipd = MmioRead32 (mI2cBase + I2C_IPD);
    if ((Ipd & I2C_IPD_NAK) != 0) {
      MmioWrite32 (mI2cBase + I2C_IPD, I2C_IPD_NAK);
      return EFI_NO_RESPONSE;
    }

    if ((Ipd & Bits) != 0) {
      MmioWrite32 (mI2cBase + I2C_IPD, Bits);
      return EFI_SUCCESS;
    }

    MicroSecondDelay (1);
  }

  return EFI_TIMEOUT;
}

STATIC
VOID
I2cStop (
  IN UINT32  Cfg
  )
{
  MmioWrite32 (mI2cBase + I2C_IPD, I2C_IPD_ALL);
  MmioWrite32 (mI2cBase + I2C_CON, I2C_CON_EN | I2C_CON_STOP | Cfg);
  I2cWaitFor (I2C_IPD_STOP);
  MmioWrite32 (mI2cBase + I2C_CON, Cfg);
}

STATIC
EFI_STATUS
I2cStart (
  IN UINT32  Con,
  IN UINT32  Cfg
  )
{
  MmioWrite32 (mI2cBase + I2C_IPD, I2C_IPD_ALL);
  MmioWrite32 (mI2cBase + I2C_IEN, 0);
  MmioWrite32 (mI2cBase + I2C_CON, I2C_CON_EN | I2C_CON_START | Con | Cfg);
  return I2cWaitFor (I2C_IPD_START);
}

STATIC
EFI_STATUS
Rk806Write (
  IN UINT8  Reg,
  IN UINT8  Value
  )
{
  EFI_STATUS  Status;
  UINT32      Cfg;

  Cfg = MmioRead32 (mI2cBase + I2C_CON) & I2C_CON_CFG;
  MmioWrite32 (mI2cBase + I2C_CON, Cfg);

  MmioWrite32 (mI2cBase + I2C_TXDATA0, ((UINT32)mAddress << 1) | ((UINT32)Reg << 8) | ((UINT32)Value << 16));
  Status = I2cStart (I2C_CON_MOD (I2C_MODE_TX), Cfg);
  if (!EFI_ERROR (Status)) {
    MmioWrite32 (mI2cBase + I2C_CON, I2C_CON_EN | I2C_CON_MOD (I2C_MODE_TX) | Cfg);
    MmioWrite32 (mI2cBase + I2C_MTXCNT, 3);
    Status = I2cWaitFor (I2C_IPD_MBTF);
  }

  I2cStop (Cfg);
  return Status;
}

STATIC
EFI_STATUS
Rk806Read (
  IN  UINT8  Reg,
  OUT UINT8  *Value
  )
{
  EFI_STATUS  Status;
  UINT32      Cfg;

  Cfg = MmioRead32 (mI2cBase + I2C_CON) & I2C_CON_CFG;
  MmioWrite32 (mI2cBase + I2C_CON, Cfg);

  MmioWrite32 (mI2cBase + I2C_MRXADDR, BIT24 | ((UINT32)mAddress << 1) | 1);
  MmioWrite32 (mI2cBase + I2C_MRXRADDR, BIT24 | Reg);
  Status = I2cStart (I2C_CON_MOD (I2C_MODE_TRX) | I2C_CON_LASTACK, Cfg);
  if (!EFI_ERROR (Status)) {
    MmioWrite32 (mI2cBase + I2C_MRXCNT, 1);
    Status = I2cWaitFor (I2C_IPD_MBRF);
    if (!EFI_ERROR (Status)) {
      *Value = (UINT8)MmioRead32 (mI2cBase + I2C_RXDATA0);
    }
  }

  I2cStop (Cfg);
  return Status;
}

/**
  Rk806Write and Rk806Read for a reset an OS asked for.  The OS's own I2C
  driver may have been stopped in the middle of a transfer (the power key
  driver uses this bus), and the first transfer after that can fail.  Each
  attempt ends in a STOP, which frees the bus for the next.
**/
STATIC
EFI_STATUS
Rk806WriteRetry (
  IN UINT8  Reg,
  IN UINT8  Value
  )
{
  EFI_STATUS  Status = EFI_DEVICE_ERROR;
  UINTN       Try;

  for (Try = 0; Try < RESET_I2C_TRIES; Try++) {
    Status = Rk806Write (Reg, Value);
    if (!EFI_ERROR (Status)) {
      break;
    }

    MicroSecondDelay (2000);
  }

  return Status;
}

STATIC
EFI_STATUS
Rk806ReadRetry (
  IN  UINT8  Reg,
  OUT UINT8  *Value
  )
{
  EFI_STATUS  Status = EFI_DEVICE_ERROR;
  UINTN       Try;

  for (Try = 0; Try < RESET_I2C_TRIES; Try++) {
    Status = Rk806Read (Reg, Value);
    if (!EFI_ERROR (Status)) {
      break;
    }

    MicroSecondDelay (2000);
  }

  return Status;
}

STATIC
EFI_STATUS
Rk806PowerOff (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT8       Cfg3;

  if (EFI_ERROR (Rk806Read (RK806_SYS_CFG3, &Cfg3))) {
    Cfg3 = 0;
  }

  Status = Rk806Write (RK806_SYS_CFG3, Cfg3 | RK806_DEV_OFF);
  if (!EFI_ERROR (Status)) {
    //
    // The rails go down within a few ms; anything after this is the
    // fallback for a PMIC that did not act.
    //
    MicroSecondDelay (500 * 1000);
  }

  return Status;
}

/**
  Restart through the PMIC: every rail off and on again.  Returns only if
  the PMIC could not be told, or did not act.
**/
STATIC
VOID
Rk806Restart (
  VOID
  )
{
  UINT8  Sleep0;
  UINT8  Cfg3;

  //
  // Disarm first.  From here on the level of GPIO0_A3 means nothing to the
  // PMIC, whichever way the reset is made in the end.  Left armed, a reset
  // of the SoC alone lets the pin float high and powers the board off; with
  // a charger in, the PMIC then starts it again as a charger start, and the
  // restart ends on the charge screen.  So a failed read does not stop
  // this: the value armed at ExitBootServices is known.
  //
  if (EFI_ERROR (Rk806ReadRetry (RK806_SLEEP_CONFIG0, &Sleep0))) {
    Sleep0 = mSleep0Valid ? mSleep0 : RK806_FUN_NULL;
  }

  if ((Sleep0 & RK806_PWRCTRL1_FUN) != RK806_FUN_NULL) {
    Rk806WriteRetry (RK806_SLEEP_CONFIG0, Sleep0 & ~RK806_PWRCTRL1_FUN);
  }

  //
  // The PMIC's own restart does not go by the pin: ask for it even if the
  // write above failed.
  //
  if (EFI_ERROR (Rk806ReadRetry (RK806_SYS_CFG3, &Cfg3))) {
    return;
  }

  Cfg3 &= ~(RK806_RST_FUN | RK806_DEV_RST | RK806_DEV_OFF);
  if (EFI_ERROR (Rk806WriteRetry (RK806_SYS_CFG3, Cfg3)) ||
      EFI_ERROR (Rk806WriteRetry (RK806_SYS_CFG3, Cfg3 | RK806_DEV_RST)))
  {
    return;
  }

  //
  // The rails go down within a few ms.
  //
  MicroSecondDelay (500 * 1000);
}

/**
  A shutdown before ExitBootServices.  ResetSystemRuntimeDxe calls this after
  the reset notifications: RkFvbDxe has written the changed settings to the
  boot disk in one of those.
**/
STATIC
VOID
EFIAPI
Rk806BootShutdown (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  EFI_STATUS  Status;

  if (ResetType == EfiResetShutdown) {
    Status = Rk806PowerOff ();
    DEBUG ((DEBUG_ERROR, "Rk806PowerOff: DEV_OFF write %r, PMIC did not cut power, trying PSCI\n", Status));
  }
}

STATIC
VOID
EFIAPI
Rk806ResetSystem (
  IN EFI_RESET_TYPE  ResetType,
  IN EFI_STATUS      ResetStatus,
  IN UINTN           DataSize,
  IN VOID            *ResetData OPTIONAL
  )
{
  EFI_STATUS  Status;

  if ((ResetType == EfiResetShutdown) && (EfiAtRuntime () || !mBootShutdown)) {
    Status = Rk806PowerOff ();
    if (!EfiAtRuntime ()) {
      DEBUG ((DEBUG_ERROR, "Rk806PowerOff: DEV_OFF write %r, PMIC did not cut power, trying PSCI\n", Status));
    }
  } else if (FixedPcdGetBool (PcdRk806RestartOnReset) && EfiAtRuntime () &&
             ((ResetType == EfiResetCold) || (ResetType == EfiResetWarm)))
  {
    Rk806Restart ();
  }

  mOriginalResetSystem (ResetType, ResetStatus, DataSize, ResetData);
}

STATIC
VOID
EFIAPI
Rk806VirtualAddressChange (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EfiConvertPointer (0x0, (VOID **)&mI2cBase);
  EfiConvertPointer (0x0, (VOID **)&mOriginalResetSystem);
}

/**
  The PMIC interrupt for the OS's power button driver: active low, only the
  power key's press and release unmasked, nothing pending.
**/
STATIC
VOID
Rk806PwrKeyArm (
  VOID
  )
{
  UINT8  Config;

  if (!EFI_ERROR (Rk806Read (RK806_GPIO_INT_CONFIG, &Config))) {
    Rk806Write (RK806_GPIO_INT_CONFIG, Config & ~RK806_INT_POL_H);
  }

  Rk806Write (RK806_INT_MSK0, (UINT8)~RK806_PWRON_EVENTS);
  Rk806Write (RK806_INT_MSK1, 0xFF);
  Rk806Write (RK806_INT_STS0, 0xFF);
  Rk806Write (RK806_INT_STS1, 0xFF);
}

/**
  GPIO0_A6, the PMIC INT line: GPIO function, input, pulled up.
**/
STATIC
VOID
Rk806PwrKeyPin (
  VOID
  )
{
  UINT8  Sts0;
  UINT8  Msk0;

  MmioWrite32 (PMU0_IOC_GPIO0A_IOMUX_SEL_H, (0xFU << (8 + 16)) | 0);
  MmioWrite32 (PMU0_IOC_GPIO0A_PULL, (0x3U << (12 + 16)) | (0x3U << 12));
  MmioWrite32 (GPIO0_BASE + GPIO_SWPORT_DDR_L, (GPIO0_A6 << 16) | 0);

  if (EFI_ERROR (Rk806Read (RK806_INT_STS0, &Sts0)) ||
      EFI_ERROR (Rk806Read (RK806_INT_MSK0, &Msk0)))
  {
    Sts0 = 0xFF;
    Msk0 = 0xFF;
  }

  DEBUG ((
    DEBUG_INFO,
    "Rk806PowerOff: power button on: GPIO0_A6 GPIO in, pull-up, level %u; INT_STS0 0x%02x INT_MSK0 0x%02x\n",
    (MmioRead32 (GPIO0_BASE + GPIO_EXT_PORT) & GPIO0_A6) != 0,
    Sts0,
    Msk0
    ));
}

/**
  Arm the PMIC for TF-A's SYSTEM_OFF: GPIO0_A3 low first, then PWRCTRL1 =
  power off.  Order matters: with the pin high (its reset pull is up) the
  second write would cut power on the spot.
**/
STATIC
VOID
EFIAPI
Rk806ExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT8  Sleep0;

  if (mPwrKey) {
    Rk806PwrKeyArm ();
  }

  MmioWrite32 (GPIO0_BASE + GPIO_SWPORT_DR_L, (GPIO0_A3 << 16) | 0);
  MmioWrite32 (GPIO0_BASE + GPIO_SWPORT_DDR_L, (GPIO0_A3 << 16) | GPIO0_A3);
  MmioWrite32 (PMU0_IOC_GPIO0A_IOMUX_SEL_L, (0xFU << (12 + 16)) | 0);
  MicroSecondDelay (10);

  if ((MmioRead32 (GPIO0_BASE + GPIO_EXT_PORT) & GPIO0_A3) != 0) {
    return;   // the pin does not read low: leave the PMIC alone
  }

  if (EFI_ERROR (Rk806Read (RK806_SLEEP_CONFIG0, &Sleep0))) {
    return;
  }

  mSleep0      = (Sleep0 & ~RK806_PWRCTRL1_FUN) | RK806_FUN_POWOFF;
  mSleep0Valid = TRUE;
  Rk806Write (RK806_SLEEP_CONFIG0, mSleep0);
}

/**
  Record why the board last powered up or reset, before anything else writes
  to the PMIC, then clear the latched interrupt status.  Reads only, apart
  from that clear.
**/
STATIC
VOID
Rk806RecordPowerEvent (
  VOID
  )
{
  STATIC CONST UINT8  Regs[] = {
    RK806_SYS_STS,   RK806_SYS_CFG0,   RK806_SYS_CFG1, RK806_SYS_CFG3, RK806_WDT_CFG,
    RK806_ON_SOURCE, RK806_OFF_SOURCE, RK806_INT_STS0, RK806_INT_STS1
  };
  UINT8    Values[ARRAY_SIZE (Regs)];
  UINTN    Index;
  BOOLEAN  Valid;

  Valid = TRUE;
  for (Index = 0; Index < ARRAY_SIZE (Regs); Index++) {
    if (EFI_ERROR (Rk806Read (Regs[Index], &Values[Index]))) {
      Values[Index] = 0;
      Valid         = FALSE;
    }
  }

  mPowerEvent.Signature    = RK806_POWER_EVENT_SIGNATURE;
  mPowerEvent.Version      = RK806_POWER_EVENT_VERSION;
  mPowerEvent.Size         = sizeof (mPowerEvent);
  mPowerEvent.GlbRstStNclr = MmioRead32 (CRU_GLBRST_ST_NCLR) & 0xFFFF;
  mPowerEvent.Flags        = Valid ? RK806_POWER_EVENT_VALID : 0;
  mPowerEvent.SysSts       = Values[0];
  mPowerEvent.SysCfg0      = Values[1];
  mPowerEvent.SysCfg1      = Values[2];
  mPowerEvent.SysCfg3      = Values[3];
  mPowerEvent.WdtCfg       = Values[4];
  mPowerEvent.OnSource     = Values[5];
  mPowerEvent.OffSource    = Values[6];
  mPowerEvent.IntSts0      = Values[7];
  mPowerEvent.IntSts1      = Values[8];

  DEBUG ((
    DEBUG_ERROR,
    "Rk806PowerOff: last power event%a: ON_SOURCE 0x%02x OFF_SOURCE 0x%02x SYS_STS 0x%02x "
    "INT_STS0 0x%02x INT_STS1 0x%02x SYS_CFG0 0x%02x SYS_CFG1 0x%02x SYS_CFG3 0x%02x WDT 0x%02x; "
    "CRU_GLBRST_ST_NCLR 0x%04x\n",
    Valid ? "" : " (PMIC did not answer every read)",
    mPowerEvent.OnSource,
    mPowerEvent.OffSource,
    mPowerEvent.SysSts,
    mPowerEvent.IntSts0,
    mPowerEvent.IntSts1,
    mPowerEvent.SysCfg0,
    mPowerEvent.SysCfg1,
    mPowerEvent.SysCfg3,
    mPowerEvent.WdtCfg,
    mPowerEvent.GlbRstStNclr
    ));

  //
  // Write 1 to clear: only the bits that were set, so a failed read
  // (value 0) clears nothing.
  //
  if (mPowerEvent.IntSts0 != 0) {
    Rk806Write (RK806_INT_STS0, mPowerEvent.IntSts0);
  }

  if (mPowerEvent.IntSts1 != 0) {
    Rk806Write (RK806_INT_STS1, mPowerEvent.IntSts1);
  }
}

/**
  First thing at every boot: PWRCTRL1 back to "null", so that nothing the
  firmware does with GPIO0_A3 can power the board off, and a record of how
  the pin came out of the reset.
**/
STATIC
VOID
Rk806DisarmAtBoot (
  VOID
  )
{
  UINT8              Sleep0;
  UINT32             Dr, Ddr, Ext, Mux;
  RK806_BOOT_RECORD  Record;
  EFI_STATUS         Status;

  Dr  = MmioRead32 (GPIO0_BASE + GPIO_SWPORT_DR_L);
  Ddr = MmioRead32 (GPIO0_BASE + GPIO_SWPORT_DDR_L);
  Ext = MmioRead32 (GPIO0_BASE + GPIO_EXT_PORT);
  Mux = MmioRead32 (PMU0_IOC_GPIO0A_IOMUX_SEL_L);

  ZeroMem (&Record, sizeof (Record));
  Record.Signature = RK806_RECORD_SIGNATURE;
  Record.Flags     = (UINT8)((((Mux >> 12) & 0xF) == 0 ? RK806_RECORD_PIN_GPIO : 0) |
                             ((Ddr & GPIO0_A3) != 0 ? RK806_RECORD_PIN_OUT : 0) |
                             ((Dr & GPIO0_A3) != 0 ? RK806_RECORD_PIN_DR : 0) |
                             ((Ext & GPIO0_A3) != 0 ? RK806_RECORD_PIN_LEVEL : 0) |
                             (mOverheat ? RK806_RECORD_OVERHEAT : 0));

  Status = Rk806Read (RK806_SLEEP_CONFIG0, &Sleep0);
  if (!EFI_ERROR (Status)) {
    Record.SleepConfig0 = Sleep0;
    Record.Flags       |= RK806_RECORD_PMIC_OK;
    if ((Sleep0 & RK806_PWRCTRL1_FUN) == RK806_FUN_POWOFF) {
      Record.Flags |= RK806_RECORD_ARMED;
    }

    //
    // Reads only.  U-Boot and Linux read the two source registers at every
    // start as well.
    //
    if (!EFI_ERROR (Rk806Read (RK806_SYS_CFG3, &Record.SysCfg3)) &&
        !EFI_ERROR (Rk806Read (RK806_ON_SOURCE, &Record.OnSource)) &&
        !EFI_ERROR (Rk806Read (RK806_OFF_SOURCE, &Record.OffSource)))
    {
      Record.Flags |= RK806_RECORD_SOURCES_OK;
    }
  }

  gRT->SetVariable (
         RK806_RECORD_NAME,
         &mRk806RecordGuid,
         EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
         sizeof (Record),
         &Record
         );

  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "Rk806PowerOff: PMIC not answering at entry\n"));
    return;
  }

  DEBUG ((
    DEBUG_INFO,
    "Rk806PowerOff: at entry SYS_CFG3 0x%02x (RST_FUN %u) ON_SOURCE 0x%02x OFF_SOURCE 0x%02x%a\n",
    Record.SysCfg3,
    Record.SysCfg3 >> 6,
    Record.OnSource,
    Record.OffSource,
    ((Record.Flags & RK806_RECORD_SOURCES_OK) != 0) ? "" : " (not all read)"
    ));

  DEBUG ((
    DEBUG_INFO,
    "Rk806PowerOff: at entry SLEEP_CONFIG0 0x%02x, GPIO0_A3 mux %u dir %a out %u level %u\n",
    Sleep0,
    (Mux >> 12) & 0xF,
    ((Ddr & GPIO0_A3) != 0) ? "out" : "in",
    (Dr & GPIO0_A3) != 0,
    (Ext & GPIO0_A3) != 0
    ));

  if ((Sleep0 & RK806_PWRCTRL1_FUN) != RK806_FUN_NULL) {
    Rk806Write (RK806_SLEEP_CONFIG0, Sleep0 & ~RK806_PWRCTRL1_FUN);
    DEBUG ((DEBUG_INFO, "Rk806PowerOff: PWRCTRL1 was armed (warm reset kept the board on), set back to null\n"));
  }
}

/**
  Say at ReadyToBoot whether the PMIC answers, and how it is set, so that a
  failed power-off can be told apart from a PMIC that is not there.
**/
STATIC
VOID
EFIAPI
Rk806ReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT8       Name, Ver, Sleep0, Cfg3;
  EFI_STATUS  Status;

  gBS->CloseEvent (Event);

  if (mPowerEvent.Signature == RK806_POWER_EVENT_SIGNATURE) {
    Status = gRT->SetVariable (
                    RK806_POWER_EVENT_NAME,
                    &mRk806PowerEventGuid,
                    EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                    sizeof (mPowerEvent),
                    &mPowerEvent
                    );
    DEBUG ((DEBUG_INFO, "Rk806PowerOff: variable %s: %r\n", RK806_POWER_EVENT_NAME, Status));
  }

  if (EFI_ERROR (Rk806Read (RK806_CHIP_NAME, &Name)) ||
      EFI_ERROR (Rk806Read (RK806_CHIP_VER, &Ver)) ||
      EFI_ERROR (Rk806Read (RK806_SLEEP_CONFIG0, &Sleep0)) ||
      EFI_ERROR (Rk806Read (RK806_SYS_CFG3, &Cfg3)))
  {
    DEBUG ((DEBUG_WARN, "Rk806PowerOff: no answer from the PMIC at I2C 0x%lx/0x%02x\n", (UINT64)mI2cBase, mAddress));
    return;
  }

  DEBUG ((
    DEBUG_INFO,
    "Rk806PowerOff: RK806 at I2C 0x%lx/0x%02x, CHIP_NAME 0x%02x VER 0x%02x SLEEP_CONFIG0 0x%02x SYS_CFG3 0x%02x\n",
    (UINT64)mI2cBase,
    mAddress,
    Name,
    Ver,
    Sleep0,
    Cfg3
    ));
}

/**
  The boot manager did not switch the board off after an overheat in time.
**/
STATIC
VOID
EFIAPI
Rk806OverheatTimeout (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS  Status;

  DEBUG ((DEBUG_ERROR, "Rk806PowerOff: still on 45 s after an overheat reset, switching off\n"));
  Status = Rk806PowerOff ();
  DEBUG ((DEBUG_ERROR, "Rk806PowerOff: the PMIC did not switch the board off (%r)\n", Status));
}

/**
  Was the last reset the thermal shutdown?  Sets mOverheat for the boot
  record and clears the cause, so that it is acted on once.
**/
STATIC
VOID
Rk806OverheatCheck (
  VOID
  )
{
  UINT32  Nclr;

  if (!FixedPcdGetBool (PcdTsadcEnable) || !FixedPcdGetBool (PcdTsadcTshutEnable)) {
    return;
  }

  Nclr = MmioRead32 (CRU_GLBRST_ST_NCLR);
  if ((Nclr & GLBRST_TSADC) == 0) {
    return;
  }

  mOverheat = TRUE;
  MmioWrite32 (CRU_GLBRST_ST_NCLR, Nclr & ~(UINT32)GLBRST_TSADC);
  DEBUG ((
    DEBUG_ERROR,
    "Rk806PowerOff: the last reset was the thermal shutdown (GLBRST_ST_NCLR 0x%04x -> 0x%04x); "
    "the boot manager says so and switches off\n",
    Nclr & 0xFFFF,
    MmioRead32 (CRU_GLBRST_ST_NCLR) & 0xFFFF
    ));
}

EFI_STATUS
EFIAPI
Rk806I2cPowerOffDxeInitialize (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS                                      Status;
  EFI_TPL                                         Tpl;
  EFI_EVENT                                       ReadyToBootEvent;
  EDKII_PLATFORM_SPECIFIC_RESET_HANDLER_PROTOCOL  *ResetHandler;

  mI2cBase = (UINTN)FixedPcdGet32 (PcdRk806I2cBase);
  mAddress = FixedPcdGet8 (PcdRk806I2cAddress);
  if (mI2cBase == 0) {
    return EFI_UNSUPPORTED;
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_NOTIFY,
                  Rk806VirtualAddressChange,
                  NULL,
                  &gEfiEventVirtualAddressChangeGuid,
                  &mVirtualAddressChangeEvent
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Rk806RecordPowerEvent ();
  Rk806OverheatCheck ();
  Rk806DisarmAtBoot ();
  if (mOverheat &&
      !EFI_ERROR (gBS->CreateEvent (EVT_TIMER | EVT_NOTIFY_SIGNAL, TPL_CALLBACK, Rk806OverheatTimeout, NULL, &mOverheatEvent)))
  {
    gBS->SetTimer (mOverheatEvent, TimerRelative, OVERHEAT_OFF_100NS);
  }

  //
  // Only on a board with a button on PWRON (PcdAcpiPwrKeySupported): a
  // stored AcpiPwrKey = 1 on any other board is ignored.
  //
  mPwrKey = FixedPcdGetBool (PcdAcpiPwrKeySupported) && (PcdGet8 (PcdAcpiPwrKey) != 0);
  if (mPwrKey) {
    Rk806PwrKeyPin ();
  }

  EfiCreateEventReadyToBootEx (TPL_CALLBACK, Rk806ReadyToBoot, NULL, &ReadyToBootEvent);

  Status = gBS->CreateEvent (
                  EVT_SIGNAL_EXIT_BOOT_SERVICES,
                  TPL_NOTIFY,
                  Rk806ExitBootServices,
                  NULL,
                  &mExitBootServicesEvent
                  );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->LocateProtocol (&gEdkiiPlatformSpecificResetHandlerProtocolGuid, NULL, (VOID **)&ResetHandler);
  if (!EFI_ERROR (Status)) {
    Status = ResetHandler->RegisterResetNotify (ResetHandler, Rk806BootShutdown);
  }

  mBootShutdown = !EFI_ERROR (Status);

  //
  // Wrap ResetSystem.  The table carries a CRC, so that is redone.
  //
  Tpl                  = gBS->RaiseTPL (TPL_HIGH_LEVEL);
  mOriginalResetSystem = gRT->ResetSystem;
  gRT->ResetSystem     = Rk806ResetSystem;
  gRT->Hdr.CRC32       = 0;
  gBS->CalculateCrc32 (gRT, gRT->Hdr.HeaderSize, &gRT->Hdr.CRC32);
  gBS->RestoreTPL (Tpl);

  return EFI_SUCCESS;
}
