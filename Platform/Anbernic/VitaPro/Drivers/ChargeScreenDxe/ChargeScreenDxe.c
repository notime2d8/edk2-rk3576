/** @file
 *
 *  Off-mode charge screen for the RG Vita Pro, as Android has one
 *  (Anbernic's BSP: "rockchip,uboot-charge" with android-charge-on, the
 *  "rockchip-charger-manager" node).
 *
 *  When to run.  With "Charge screen" on in setup, early in BDS
 *  (PlatformBootManagerLib calls Run through RockchipChargeScreen.h), this
 *  start is taken for a charger start when all of these hold:
 *    - a charger supplies the port (SGM41542 power good, not its own boost);
 *    - the RK806 switched on because of VDC, not the power key, a restart
 *      (RESETB, DEV_RST) or its watchdog: ON_SOURCE in Rk806BootRecord,
 *      which Rk806I2cPowerOffDxe keeps from before anything wrote to the
 *      PMIC.  Bits as read on the board on November 30, 2026
 *      (b7 key, b6 VDC, b5 RESETB, b4 long press, b2 DEV_RST, b1 watchdog;
 *      unchecked against a datasheet; 0x40 was read after a Windows
 *      shutdown with a charger in, Porting.md);
 *    - the PMIC went through its own power cycle: PWRCTRL1 was not still
 *      armed from the last ExitBootServices (a PSCI reset of the SoC alone
 *      leaves it armed and ON_SOURCE as it was);
 *    - the SoC was not reset on its own either (a firmware reset before any
 *      OS, which leaves the PMIC's registers and ON_SOURCE alone):
 *      CRU_GLBRST_ST_NCLR, which a power cycle clears, has no reset cause.
 *  Anything missing or unreadable means a normal start.  This covers the
 *  case on the to-do list: Windows shut down with a charger in, and the
 *  RK806's VDC power-on source started the Vita again at once.
 *
 *  On the screen: the battery, its charge in percent and what the charger
 *  does; the backlight goes off after 30 s and a press of the power button
 *  brings it back.  Holding the power button for a second returns to BDS
 *  and the OS starts, if the battery has at least 3 % and 3.45 V (the BSP's
 *  uboot-exit-charge-level and -voltage).  Taking the charger away for
 *  3 s switches the Vita off (with no charger the RK806 stays off).
 *  BatteryRuntimeDxe keeps the charger set up and Power Delivery going
 *  while the screen runs (VitaCharger.h); the charge LED is amber while
 *  charging and green when full.
 *
 *  While the screen runs, parts it does not need are off (ChargePower.c).
 *  They are on again before the OS starts and before a switch-off; if a power
 *  domain is not, the Vita restarts instead of starting the OS.  The NV variable
 *  ChargeScreenSave (one byte, CHARGE_SAVE_*) chooses them, all without it.
 *  What was measured is in ChargeScreenLog (ChargeLog.h).
 *
 *  The power key is read from the RK806's INT_STS0 over I2C1: PWRON_FALL
 *  (press) and PWRON_RISE (release), bits 0 and 1, write 1 to clear.  The
 *  two events are unmasked while the screen runs and the mask is put back
 *  afterwards.
 *
 *  Not a charger start, and no charger: a battery under 3.35 V (the BSP's
 *  uboot-low-power-voltage, three readings in a row) shows an empty
 *  battery for three seconds and switches the Vita off instead of letting
 *  Windows start and brown out.
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/GpioLib.h>
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/Rk3576PwmLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/GraphicsOutput.h>
#include <Protocol/HiiFont.h>
#include <Protocol/I2cMaster.h>
#include <Protocol/RockchipChargeScreen.h>
#include <Protocol/RockchipI2cMasterProtocol.h>

#include "../../Include/VitaCharger.h"
#include "ChargeLog.h"
#include "ChargePower.h"

//
// Thresholds (Anbernic's BSP charge-animation node).
//
#define LOW_POWER_MV          3350    // rockchip,uboot-low-power-voltage
#define SCREEN_ON_MV          3400    // rockchip,screen-on-voltage
#define START_MIN_MV          3450    // rockchip,uboot-exit-charge-voltage
#define START_MIN_CHARGE      300     // rockchip,uboot-exit-charge-level, 0.01 %

#define SERVICE_PERIOD_MS     3       // as vitausbc polls Power Delivery
#define KEY_POLL_MS           20
#define HOLD_TO_START_MS      1000
#define SCREEN_TIMEOUT_MS     30000
#define UNPLUG_OFF_MS         3000
#define BATTERY_READ_MS       2000
#define ANIMATION_STEP_MS     500
#define MESSAGE_MS            3000
#define COMPARE_MS            480000  // CHARGE_SAVE_COMPARE: this long with and without
#define CHARGE_BRIGHTNESS     40      // percent at most, of the setup brightness

//
// RK806 (mainline rk808.h; ON_SOURCE bits from the boot record report).
//
#define RK806_SYS_STS         0x5D    // bit 7 PWRON_STS: the key's level, live (rk806-core.c)
#define RK806_PWRON_STS       BIT7
#define RK806_PWRON_KEY       0x76
#define RK806_GPIO_INT_CONFIG 0x7B
#define RK806_INT_STS0        0x77
#define RK806_INT_MSK0        0x78
#define RK806_PWRON_FALL      BIT0
#define RK806_PWRON_RISE      BIT1
#define RK806_PWRON_EVENTS    (RK806_PWRON_FALL | RK806_PWRON_RISE)
#define RK806_ON_KEY          BIT7
#define RK806_ON_VDC          BIT6
#define RK806_ON_RESETB       BIT5
#define RK806_ON_LONG_PRESS   BIT4
#define RK806_ON_DEV_RST      BIT2
#define RK806_ON_WATCHDOG     BIT1
#define RK806_ON_NOT_CHARGER  (RK806_ON_KEY | RK806_ON_RESETB | RK806_ON_LONG_PRESS | \
                               RK806_ON_DEV_RST | RK806_ON_WATCHDOG)
#define RK806_I2C_BUS         1

//
// Rk806BootRecord (Rk806I2cPowerOffDxe).
//
#define RK806_RECORD_NAME        L"Rk806BootRecord"
#define RK806_RECORD_SIGNATURE   SIGNATURE_32 ('R', '8', '0', '6')
#define RK806_RECORD_PMIC_OK     BIT0
#define RK806_RECORD_ARMED       BIT1
#define RK806_RECORD_SOURCES_OK  BIT6
#define RK806_RECORD_OVERHEAT    BIT7

#pragma pack (1)
typedef struct {
  UINT32    Signature;
  UINT8     Flags;
  UINT8     SleepConfig0;
  UINT8     SysCfg3;
  UINT8     OnSource;
  UINT8     OffSource;
  UINT8     Reserved[3];
} RK806_BOOT_RECORD;
#pragma pack ()

//
// ChargeScreenRecord: what the key reads returned on the last run of this
// screen, kept so that it can be read from the OS (no photo of the screen
// needed).  Written 20 s after the screen starts, at the first key event
// or level change, and when the screen is left.
//
#define CHARGE_RECORD_NAME       L"ChargeScreenRecord"
#define CHARGE_RECORD_SIGNATURE  SIGNATURE_32 ('C', 'S', 'R', '1')
#define CHARGE_EXIT_RUNNING      0
#define CHARGE_EXIT_KEY_EVENT    1
#define CHARGE_EXIT_KEY_LEVEL    2
#define CHARGE_EXIT_REPLUG       3
#define CHARGE_EXIT_UNREADABLE   4
#define CHARGE_EXIT_UNPLUGGED    5

#pragma pack (1)
typedef struct {
  UINT32    Signature;
  UINT8     Exit;
  UINT8     Writes;
  UINT8     MaskAtEntry;      // INT_MSK0
  UINT8     StatusAtEntry;    // INT_STS0
  UINT8     SysStsAtEntry;    // SYS_STS
  UINT8     PwronKey;         // PWRON_KEY
  UINT8     IntConfig;        // GPIO_INT_CONFIG
  UINT8     EntryErrors;      // bit per entry read that failed
  UINT8     LastRaw;          // INT_STS0, last read
  UINT8     LastSysSts;       // SYS_STS, last read
  UINT16    Seconds;
  UINT32    Reads;
  UINT32    Errors;
  UINT32    Events;
  UINT32    LevelReads;
  UINT32    LevelErrors;
  UINT32    LevelChanges;
} CHARGE_SCREEN_RECORD;
#pragma pack ()

STATIC EFI_GUID  mChargeRecordGuid = {
  0x7d3a1c52, 0x4be9, 0x4f0e, { 0x9a, 0x61, 0x2c, 0x8e, 0x55, 0xd0, 0x13, 0xa7 }
};

STATIC EFI_GUID  mRk806RecordGuid = {
  0xc5f2121d, 0xb3c8, 0x45fe, { 0x95, 0xab, 0x6e, 0xea, 0x14, 0x1e, 0x45, 0x7f }
};

//
// CRU_GLBRST_ST_NCLR: why the SoC last reset (global soft reset, TSADC,
// watchdogs), kept across a reset of the SoC and lost in a power cycle.
//
#define CRU_GLBRST_ST_NCLR    (0x27200000U + 0x0C14)
#define GLBRST_CAUSES         0xFFFFU

//
// Status LEDs (Vita DTS gpio-leds): amber GPIO3_A4, green A5, red A6.
//
#define LED_GROUP             3

//
// Colours.
//
#define RGB(R, G, B)  { (B), (G), (R), 0 }

STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mBlack    = RGB (0x00, 0x00, 0x00);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mWhite    = RGB (0xF5, 0xF5, 0xF5);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mGrey     = RGB (0x90, 0x90, 0x90);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mDark     = RGB (0x26, 0x26, 0x26);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mGreen    = RGB (0x43, 0xA0, 0x47);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mGreenDim = RGB (0x1B, 0x4D, 0x20);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mAmber    = RGB (0xFF, 0xA0, 0x00);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mAmberDim = RGB (0x5C, 0x3A, 0x00);
STATIC CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  mRed      = RGB (0xE5, 0x39, 0x35);

typedef struct {
  UINTN    X;
  UINTN    Y;
  UINTN    Width;
  UINTN    Height;
} RECT;

typedef struct {
  BOOLEAN                      Valid;
  VITA_BATTERY_TELEMETRY_V2    Battery;
  VITA_CHARGER_STATE           Charger;
  UINTN                        Animation;     // 0..3 while charging
  CONST CHAR16                 *Message;      // replaces the status line for a while
  UINT64                       MessageUntil;
} SCREEN_STATE;

STATIC EFI_GUID                      mChargerGuid = VITA_CHARGER_PROTOCOL_GUID;
STATIC VITA_CHARGER_PROTOCOL         *mCharger;
STATIC EFI_I2C_MASTER_PROTOCOL       *mPmic;
STATIC EFI_GRAPHICS_OUTPUT_PROTOCOL  *mGop;
STATIC EFI_HII_FONT_PROTOCOL         *mFont;
STATIC UINTN                         mWidth;
STATIC UINTN                         mHeight;
STATIC UINT8                         mPmicMask;
STATIC BOOLEAN                       mPmicMaskSaved;
// Test aid (December 1, 2026): on the first run on the handheld the power
// button did nothing on this screen. What the key reads return goes into the
// record, which shows whether the PMIC answers and ever reports the key.
STATIC UINT32                        mKeyReads;
STATIC UINT32                        mKeyErrors;
STATIC UINT32                        mKeyEvents;
STATIC UINT8                         mKeyLastRaw;
STATIC EFI_STATUS                    mKeyLastStatus;
// The key's level (SYS_STS bit 7, 1 = up), read beside the events.
STATIC UINT32                        mLevelReads;
STATIC UINT32                        mLevelErrors;
STATIC UINT32                        mLevelChanges;
STATIC UINT8                         mLevelLast;
STATIC BOOLEAN                       mLevelKnown;
STATIC CHARGE_SCREEN_RECORD          mRecord;
STATIC UINT64                        mRecordStart;
STATIC BOOLEAN                       mScreenOn;
STATIC CHARGE_LOG                    mLog;
STATIC INT64                         mLogSum;       // battery mA since the last line
STATIC UINT32                        mLogReadings;
STATIC CHAR16                        mLastStatus[64];
STATIC CHAR16                        mLastPercent[8];

STATIC
UINT64
NowMs (
  VOID
  )
{
  return DivU64x32 (GetTimeInNanoSecond (GetPerformanceCounter ()), 1000000U);
}

//
// RK806 over I2C1.
//
typedef struct {
  UINTN                OperationCount;
  EFI_I2C_OPERATION    Operation[2];
} I2C_REQUEST_2;

EFI_STATUS
PmicRead (
  IN  UINT8  Register,
  OUT UINT8  *Value
  )
{
  EFI_STATUS     Status;
  I2C_REQUEST_2  Request = {
    2, { { 0, 1, &Register }, { I2C_FLAG_READ, 1, Value } }
  };

  Status = mPmic->StartRequest (
                    mPmic,
                    FixedPcdGet8 (PcdRk806I2cAddress),
                    (EFI_I2C_REQUEST_PACKET *)&Request,
                    NULL,
                    NULL
                    );
  if (!EFI_ERROR (Status) && (Request.Operation[1].LengthInBytes != 1)) {
    Status = EFI_DEVICE_ERROR;
  }

  return Status;
}

EFI_STATUS
PmicWrite (
  IN UINT8  Register,
  IN UINT8  Value
  )
{
  UINT8                   Data[2] = { Register, Value };
  EFI_I2C_REQUEST_PACKET  Request = { 1, { { 0, 2, Data } } };

  return mPmic->StartRequest (mPmic, FixedPcdGet8 (PcdRk806I2cAddress), &Request, NULL, NULL);
}

STATIC
EFI_I2C_MASTER_PROTOCOL *
FindI2cBus (
  IN UINT8  BusNumber
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Index;
  ROCKCHIP_I2C_MASTER_PROTOCOL  *Bus;
  EFI_I2C_MASTER_PROTOCOL       *Master;

  Master = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gRockchipI2cMasterProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    if (!EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gRockchipI2cMasterProtocolGuid, (VOID **)&Bus)) &&
        (Bus->Bus == BusNumber) &&
        !EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiI2cMasterProtocolGuid, (VOID **)&Master)))
    {
      break;
    }

    Master = NULL;
  }

  FreePool (Handles);
  return Master;
}

/**
  Unmask the power key's press and release and drop what is pending (the
  press that may have started the board, a press from before).
**/
STATIC
VOID
PowerKeyOpen (
  VOID
  )
{
  if (!EFI_ERROR (PmicRead (RK806_INT_MSK0, &mPmicMask))) {
    mPmicMaskSaved = TRUE;
    PmicWrite (RK806_INT_MSK0, mPmicMask & (UINT8)~RK806_PWRON_EVENTS);
  }

  PmicWrite (RK806_INT_STS0, RK806_PWRON_EVENTS);
}

/**
  Save the record (at most a handful of times a run: the store is flash).
**/
STATIC
VOID
RecordSave (
  IN UINT8  Exit
  )
{
  if (mRecord.Writes >= 6) {
    return;
  }

  mRecord.Signature    = CHARGE_RECORD_SIGNATURE;
  mRecord.Exit         = Exit;
  mRecord.Writes++;
  mRecord.LastRaw      = mKeyLastRaw;
  mRecord.LastSysSts   = mLevelLast;
  mRecord.Seconds      = (UINT16)MIN (DivU64x32 (NowMs () - mRecordStart, 1000), 0xFFFF);
  mRecord.Reads        = mKeyReads;
  mRecord.Errors       = mKeyErrors;
  mRecord.Events       = mKeyEvents;
  mRecord.LevelReads   = mLevelReads;
  mRecord.LevelErrors  = mLevelErrors;
  mRecord.LevelChanges = mLevelChanges;
  gRT->SetVariable (
         CHARGE_RECORD_NAME,
         &mChargeRecordGuid,
         EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
         sizeof (mRecord),
         &mRecord
         );
}

/**
  The PMIC's key registers as the screen finds them, and the key's level
  now.
**/
STATIC
VOID
PowerKeyEntryState (
  VOID
  )
{
  UINT8  Value;

  ZeroMem (&mRecord, sizeof (mRecord));
  mRecordStart = NowMs ();
  if (EFI_ERROR (PmicRead (RK806_INT_MSK0, &mRecord.MaskAtEntry))) {
    mRecord.EntryErrors |= BIT0;
  }

  if (EFI_ERROR (PmicRead (RK806_INT_STS0, &mRecord.StatusAtEntry))) {
    mRecord.EntryErrors |= BIT1;
  }

  if (EFI_ERROR (PmicRead (RK806_PWRON_KEY, &mRecord.PwronKey))) {
    mRecord.EntryErrors |= BIT3;
  }

  if (EFI_ERROR (PmicRead (RK806_GPIO_INT_CONFIG, &mRecord.IntConfig))) {
    mRecord.EntryErrors |= BIT4;
  }

  mLevelKnown = FALSE;
  if (EFI_ERROR (PmicRead (RK806_SYS_STS, &Value))) {
    mRecord.EntryErrors |= BIT2;
  } else {
    mRecord.SysStsAtEntry = Value;
    mLevelLast            = Value;
    mLevelKnown           = TRUE;
  }
}

/**
  TRUE while the key is down: PWRON_STS is 1 with the key up (0xC0 at rest,
  0x40 pressed, measured on the handheld).
**/
STATIC
BOOLEAN
PowerKeyDown (
  VOID
  )
{
  UINT8  Value;

  if (!mLevelKnown) {
    return FALSE;
  }

  mLevelReads++;
  if (EFI_ERROR (PmicRead (RK806_SYS_STS, &Value))) {
    mLevelErrors++;
    return FALSE;
  }

  if (((Value ^ mLevelLast) & RK806_PWRON_STS) != 0) {
    mLevelChanges++;
  }

  mLevelLast = Value;
  return (Value & RK806_PWRON_STS) == 0;
}

STATIC
VOID
PowerKeyClose (
  VOID
  )
{
  if (mPmicMaskSaved) {
    PmicWrite (RK806_INT_MSK0, mPmicMask);
    mPmicMaskSaved = FALSE;
  }

  PmicWrite (RK806_INT_STS0, RK806_PWRON_EVENTS);
}

/**
  The power key events since the last call, cleared.
**/
STATIC
UINT8
PowerKeyEvents (
  VOID
  )
{
  UINT8  Status;

  mKeyReads++;
  mKeyLastStatus = PmicRead (RK806_INT_STS0, &Status);
  if (EFI_ERROR (mKeyLastStatus)) {
    mKeyErrors++;
    return 0;
  }

  mKeyLastRaw = Status;
  Status     &= RK806_PWRON_EVENTS;
  if (Status != 0) {
    mKeyEvents++;
    PmicWrite (RK806_INT_STS0, Status);
  }

  return Status;
}

//
// Backlight (PWM1 channel 3, as the board library sets it) and LEDs.
//
STATIC
UINT32
SetupBrightness (
  VOID
  )
{
  return MIN (MAX (PcdGet8 (PcdDisplayBrightness), 10), 100);
}

STATIC
VOID
Backlight (
  IN UINT32  Percent
  )
{
  Rk3576PwmStart (1, 3, 25000, 250 * Percent, FALSE);
}

STATIC
VOID
Leds (
  IN BOOLEAN  Amber,
  IN BOOLEAN  Green,
  IN BOOLEAN  Red
  )
{
  GpioPinWrite (LED_GROUP, GPIO_PIN_PA4, Amber);
  GpioPinWrite (LED_GROUP, GPIO_PIN_PA5, Green);
  GpioPinWrite (LED_GROUP, GPIO_PIN_PA6, Red);
}

//
// Drawing.  The GOP rotates for the panel; everything here is in its
// (landscape) coordinates.
//
STATIC
VOID
Fill (
  IN UINTN                                X,
  IN UINTN                                Y,
  IN UINTN                                Width,
  IN UINTN                                Height,
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Color
  )
{
  if ((Width == 0) || (Height == 0) || (X >= mWidth) || (Y >= mHeight)) {
    return;
  }

  Width  = MIN (Width, mWidth - X);
  Height = MIN (Height, mHeight - Y);
  mGop->Blt (mGop, (EFI_GRAPHICS_OUTPUT_BLT_PIXEL *)Color, EfiBltVideoFill, 0, 0, X, Y, Width, Height, 0);
}

/**
  Text in the system font (8 x 19), enlarged Scale times, centred on
  CenterX.  Clears the full width of the line first.  Nothing is drawn if
  there is no font.
**/
STATIC
VOID
DrawText (
  IN CONST CHAR16                         *Text,
  IN UINTN                                Y,
  IN UINTN                                Scale,
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Color
  )
{
  EFI_STATUS                     Status;
  EFI_IMAGE_OUTPUT               Image;
  EFI_IMAGE_OUTPUT               *ImagePtr;
  EFI_FONT_DISPLAY_INFO          *Info;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Glyphs;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Scaled;
  UINTN                          Width;
  UINTN                          Height;
  UINTN                          OutWidth;
  UINTN                          OutHeight;
  UINTN                          X;
  UINTN                          Row;

  Fill (0, Y, mWidth, EFI_GLYPH_HEIGHT * Scale, &mBlack);
  if ((mFont == NULL) || (Text == NULL) || (Text[0] == L'\0')) {
    return;
  }

  Width     = StrLen (Text) * EFI_GLYPH_WIDTH;
  Height    = EFI_GLYPH_HEIGHT;
  OutWidth  = Width * Scale;
  OutHeight = Height * Scale;
  if (OutWidth > mWidth) {
    return;
  }

  Glyphs = AllocateZeroPool (Width * Height * sizeof (*Glyphs));
  Scaled = AllocatePool (OutWidth * OutHeight * sizeof (*Scaled));
  Info   = AllocateZeroPool (sizeof (*Info));
  if ((Glyphs == NULL) || (Scaled == NULL) || (Info == NULL)) {
    goto Done;
  }

  CopyMem (&Info->ForegroundColor, Color, sizeof (*Color));
  CopyMem (&Info->BackgroundColor, &mBlack, sizeof (mBlack));
  // FontInfoMask 0: the system font, as PrintXY asks for it.

  Image.Width        = (UINT16)Width;
  Image.Height       = (UINT16)Height;
  Image.Image.Bitmap = Glyphs;
  ImagePtr           = &Image;
  Status             = mFont->StringToImage (
                                mFont,
                                EFI_HII_IGNORE_IF_NO_GLYPH | EFI_HII_OUT_FLAG_CLIP |
                                EFI_HII_OUT_FLAG_CLIP_CLEAN_X | EFI_HII_OUT_FLAG_CLIP_CLEAN_Y |
                                EFI_HII_IGNORE_LINE_BREAK,
                                (EFI_STRING)Text,
                                Info,
                                &ImagePtr,
                                0,
                                0,
                                NULL,
                                NULL,
                                NULL
                                );
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  for (Row = 0; Row < OutHeight; Row++) {
    for (X = 0; X < OutWidth; X++) {
      Scaled[Row * OutWidth + X] = Glyphs[(Row / Scale) * Width + X / Scale];
    }
  }

  mGop->Blt (
          mGop,
          Scaled,
          EfiBltBufferToVideo,
          0,
          0,
          (mWidth - OutWidth) / 2,
          Y,
          OutWidth,
          OutHeight,
          0
          );

Done:
  if (Glyphs != NULL) {
    FreePool (Glyphs);
  }

  if (Scaled != NULL) {
    FreePool (Scaled);
  }

  if (Info != NULL) {
    FreePool (Info);
  }
}

//
// Seven-segment digits: a b c d e f g = bits 0..6.
//
STATIC CONST UINT8  mSegments[10] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };

STATIC
VOID
DrawDigit (
  IN UINTN                                X,
  IN UINTN                                Y,
  IN UINTN                                Width,
  IN UINTN                                Height,
  IN UINTN                                Digit,
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Color
  )
{
  UINTN  T;
  UINTN  Mid;
  UINTN  Upper;
  UINTN  Lower;
  UINT8  S;

  S     = mSegments[Digit % 10];
  T     = Width / 5;
  Mid   = Y + (Height - T) / 2;               // top of the middle bar
  Upper = Mid - (Y + T);                      // height of an upper side bar
  Lower = (Y + Height - T) - (Mid + T);       // height of a lower side bar

  // Bars.
  if (S & BIT0) { Fill (X + T, Y, Width - 2 * T, T, Color); }
  if (S & BIT1) { Fill (X + Width - T, Y + T, T, Upper, Color); }
  if (S & BIT2) { Fill (X + Width - T, Mid + T, T, Lower, Color); }
  if (S & BIT3) { Fill (X + T, Y + Height - T, Width - 2 * T, T, Color); }
  if (S & BIT4) { Fill (X, Mid + T, T, Lower, Color); }
  if (S & BIT5) { Fill (X, Y + T, T, Upper, Color); }
  if (S & BIT6) { Fill (X + T, Mid, Width - 2 * T, T, Color); }

  // Corners, wherever a bar meets them: a block face rather than a
  // segmented one.
  if (S & (BIT0 | BIT5)) { Fill (X, Y, T, T, Color); }
  if (S & (BIT0 | BIT1)) { Fill (X + Width - T, Y, T, T, Color); }
  if (S & (BIT5 | BIT4 | BIT6)) { Fill (X, Mid, T, T, Color); }
  if (S & (BIT1 | BIT2 | BIT6)) { Fill (X + Width - T, Mid, T, T, Color); }
  if (S & (BIT4 | BIT3)) { Fill (X, Y + Height - T, T, T, Color); }
  if (S & (BIT2 | BIT3)) { Fill (X + Width - T, Y + Height - T, T, T, Color); }
}

STATIC
VOID
DrawPercentSign (
  IN UINTN                                X,
  IN UINTN                                Y,
  IN UINTN                                Width,
  IN UINTN                                Height,
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Color
  )
{
  UINTN  T;
  UINTN  Ring;
  UINTN  Steps;
  UINTN  Index;

  T    = Width / 6;
  Ring = Width * 2 / 5;

  // Two small rings.
  Fill (X, Y, Ring, T, Color);
  Fill (X, Y + Ring - T, Ring, T, Color);
  Fill (X, Y, T, Ring, Color);
  Fill (X + Ring - T, Y, T, Ring, Color);
  Fill (X + Width - Ring, Y + Height - Ring, Ring, T, Color);
  Fill (X + Width - Ring, Y + Height - T, Ring, T, Color);
  Fill (X + Width - Ring, Y + Height - Ring, T, Ring, Color);
  Fill (X + Width - T, Y + Height - Ring, T, Ring, Color);

  // The stroke, bottom left to top right.
  Steps = MAX (Height / MAX (T / 3, 1), 1);
  for (Index = 0; Index <= Steps; Index++) {
    Fill (
      X + (Width - T) * Index / Steps,
      Y + (Height - T) - (Height - T) * Index / Steps,
      T,
      T,
      Color
      );
  }
}

/**
  The battery outline, its fill and, while charging, the part that fills
  up step by step.
**/
STATIC
VOID
DrawBattery (
  IN UINTN                                Charge,      // 0.01 %
  IN UINTN                                Animation,   // 0: none
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Color,
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Dim
  )
{
  RECT   Body;
  RECT   Inner;
  UINTN  Border;
  UINTN  Gap;
  UINTN  Level;
  UINTN  Extra;

  Body.Width  = mWidth * 30 / 100;
  Body.Height = mHeight * 22 / 100;
  Body.X      = (mWidth - Body.Width) / 2;
  Body.Y      = mHeight * 12 / 100;
  Border      = MAX (Body.Height / 18, 2);
  Gap         = Border;

  Fill (Body.X, Body.Y, Body.Width, Border, &mWhite);
  Fill (Body.X, Body.Y + Body.Height - Border, Body.Width, Border, &mWhite);
  Fill (Body.X, Body.Y, Border, Body.Height, &mWhite);
  Fill (Body.X + Body.Width - Border, Body.Y, Border, Body.Height, &mWhite);
  // The terminal.
  Fill (Body.X + Body.Width, Body.Y + Body.Height / 3, Border * 2, Body.Height / 3, &mWhite);

  Inner.X      = Body.X + Border + Gap;
  Inner.Y      = Body.Y + Border + Gap;
  Inner.Width  = Body.Width - 2 * (Border + Gap);
  Inner.Height = Body.Height - 2 * (Border + Gap);

  Level = Inner.Width * MIN (Charge, 10000) / 10000;
  if ((Charge > 0) && (Level == 0)) {
    Level = 1;
  }

  Extra = (Animation == 0) ? 0 : (Inner.Width - Level) * Animation / 3;

  // Each pixel once: no flicker when this is redrawn.
  Fill (Inner.X, Inner.Y, Level, Inner.Height, Color);
  Fill (Inner.X + Level, Inner.Y, Extra, Inner.Height, Dim);
  Fill (Inner.X + Level + Extra, Inner.Y, Inner.Width - Level - Extra, Inner.Height, &mDark);
  // The gap between the border and the fill.
  Fill (Body.X + Border, Body.Y + Border, Body.Width - 2 * Border, Gap, &mBlack);
  Fill (Body.X + Border, Body.Y + Body.Height - Border - Gap, Body.Width - 2 * Border, Gap, &mBlack);
  Fill (Body.X + Border, Inner.Y, Gap, Inner.Height, &mBlack);
  Fill (Inner.X + Inner.Width, Inner.Y, Gap, Inner.Height, &mBlack);
}

STATIC
VOID
DrawPercent (
  IN UINTN                                Charge,      // 0.01 %
  IN CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Color
  )
{
  UINTN  Percent;
  UINTN  Digits[3];
  UINTN  Count;
  UINTN  DigitWidth;
  UINTN  DigitHeight;
  UINTN  Space;
  UINTN  Total;
  UINTN  X;
  UINTN  Y;
  UINTN  Index;

  Percent     = MIN ((Charge + 50) / 100, 100);
  DigitHeight = mHeight * 20 / 100;
  DigitWidth  = DigitHeight * 11 / 20;
  Space       = DigitWidth / 4;
  Y           = mHeight * 42 / 100;

  Count = 0;
  if (Percent >= 100) {
    Digits[Count++] = 1;
  }

  if (Percent >= 10) {
    Digits[Count++] = (Percent / 10) % 10;
  }

  Digits[Count++] = Percent % 10;

  Total = Count * (DigitWidth + Space) + DigitWidth;
  X     = (mWidth - Total) / 2;
  Fill (0, Y, mWidth, DigitHeight, &mBlack);
  for (Index = 0; Index < Count; Index++) {
    DrawDigit (X, Y, DigitWidth, DigitHeight, Digits[Index], Color);
    X += DigitWidth + Space;
  }

  DrawPercentSign (X, Y, DigitWidth, DigitHeight, Color);
}

STATIC
UINTN
StatusLineY (
  VOID
  )
{
  return mHeight * 70 / 100;
}

STATIC
UINTN
HintLineY (
  VOID
  )
{
  return mHeight * 84 / 100;
}

/**
  Everything that changed since the last call, or all of it.
**/
STATIC
VOID
DrawScreen (
  IN SCREEN_STATE  *State,
  IN BOOLEAN       All
  )
{
  CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Color;
  CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Dim;
  CHAR16                               Status[64];
  CHAR16                               Percent[8];
  UINTN                                Charge;
  BOOLEAN                              Charging;
  BOOLEAN                              Full;

  if (All) {
    Fill (0, 0, mWidth, mHeight, &mBlack);
    mLastStatus[0]  = L'\0';
    mLastPercent[0] = L'\0';
    DrawText (L"Hold power, or unplug and replug, to start", HintLineY (), 2, &mGrey);
  }

  Charge   = State->Valid ? State->Battery.Charge : 0;
  Charging = State->Valid && ((State->Battery.Flags & VITA_BATTERY_CHARGING) != 0);
  Full     = State->Valid && ((State->Battery.Flags & VITA_BATTERY_FULL) != 0);
  if (Full || (Charge >= 2000)) {
    Color = &mGreen;
    Dim   = &mGreenDim;
  } else if (Charge >= 500) {
    Color = &mAmber;
    Dim   = &mAmberDim;
  } else {
    Color = &mRed;
    Dim   = &mAmberDim;
  }

  DrawBattery (Charge, Charging ? State->Animation + 1 : 0, Color, Dim);

  if (State->Valid) {
    UnicodeSPrint (Percent, sizeof (Percent), L"%u", (UINT32)MIN ((Charge + 50) / 100, 100));
  } else {
    StrCpyS (Percent, ARRAY_SIZE (Percent), L"-");
  }

  if (StrCmp (Percent, mLastPercent) != 0) {
    StrCpyS (mLastPercent, ARRAY_SIZE (mLastPercent), Percent);
    if (State->Valid) {
      DrawPercent (Charge, &mWhite);
    } else {
      Fill (0, mHeight * 42 / 100, mWidth, mHeight * 20 / 100, &mBlack);
    }
  }

  if ((State->Message != NULL) && (NowMs () < State->MessageUntil)) {
    StrCpyS (Status, ARRAY_SIZE (Status), State->Message);
  } else if (!State->Valid) {
    StrCpyS (Status, ARRAY_SIZE (Status), L"Battery not answering");
  } else if (Full) {
    StrCpyS (Status, ARRAY_SIZE (Status), L"Charged");
  } else if (Charging && (State->Charger.PdMillivolts >= 6000)) {
    UnicodeSPrint (
      Status,
      sizeof (Status),
      L"Charging at %u.%u V",
      State->Charger.PdMillivolts / 1000,
      (State->Charger.PdMillivolts % 1000) / 100
      );
  } else if (Charging) {
    StrCpyS (Status, ARRAY_SIZE (Status), L"Charging");
  } else {
    StrCpyS (Status, ARRAY_SIZE (Status), L"Not charging");
  }

  if (StrCmp (Status, mLastStatus) != 0) {
    StrCpyS (mLastStatus, ARRAY_SIZE (mLastStatus), Status);
    DrawText (Status, StatusLineY (), 3, (State->Message != NULL) ? &mAmber : &mWhite);
  }
}

STATIC
VOID
ScreenOn (
  IN SCREEN_STATE  *State
  )
{
  if (!mScreenOn) {
    ChargePowerScreen (TRUE);
  }

  DrawScreen (State, TRUE);
  if (!mScreenOn) {
    Backlight (MIN (SetupBrightness (), CHARGE_BRIGHTNESS));
    mScreenOn = TRUE;
  }
}

STATIC
VOID
ScreenOff (
  VOID
  )
{
  Backlight (0);
  mScreenOn = FALSE;
  ChargePowerScreen (FALSE);
}

STATIC
BOOLEAN
ReadBattery (
  OUT VITA_BATTERY_TELEMETRY_V2  *Battery
  )
{
  UINTN  Try;

  for (Try = 0; Try < 3; Try++) {
    if (!EFI_ERROR (mCharger->ReadBattery (Battery))) {
      return TRUE;
    }

    MicroSecondDelay (50000);
  }

  return FALSE;
}

STATIC
VOID
UpdateLeds (
  IN SCREEN_STATE  *State
  )
{
  BOOLEAN  Charging;

  Charging = State->Valid && ((State->Battery.Flags & VITA_BATTERY_CHARGING) != 0);
  Leds (Charging, !Charging, FALSE);
}

/**
  The savings to use: all, or what ChargeScreenSave says.
**/
STATIC
UINT8
WantedSavings (
  VOID
  )
{
  UINT8  Value;
  UINTN  Size;

  Size = sizeof (Value);
  if (EFI_ERROR (gRT->GetVariable (L"ChargeScreenSave", &mChargeRecordGuid, NULL, &Size, &Value)) ||
      (Size != sizeof (Value)))
  {
    return CHARGE_SAVE_ALL;
  }

  return Value;
}

/**
  A line of the log, from the last battery reading and the mean current.
**/
STATIC
VOID
LogLine (
  IN SCREEN_STATE  *State,
  IN UINT8         Savings
  )
{
  CHARGE_LOG_LINE  Line;
  UINT32           Limit;
  UINT8            AtLimit;

  // A line without a reading stays 0, to keep the lines evenly spaced.
  ZeroMem (&Line, sizeof (Line));
  if (State->Valid && (mLogReadings != 0)) {
    Line.Charge      = (UINT16)State->Battery.Charge;
    Line.Millivolts  = (UINT16)State->Battery.Millivolts;
    Line.Milliamps   = (INT16)DivS64x64Remainder (mLogSum, mLogReadings, NULL);
    Line.DeciCelsius = (INT16)State->Battery.DeciCelsius;
    Line.Flags       = (UINT8)State->Battery.Flags;
  }

  if (EFI_ERROR (mCharger->ReadInput (&Limit, &AtLimit))) {
    Limit   = 0;
    AtLimit = 0;
  }

  Line.InputMilliamps  = (UINT16)Limit;
  Line.InputMillivolts = (UINT16)State->Charger.PdMillivolts;
  Line.Flags          |= AtLimit | (mScreenOn ? CHARGE_LOG_LIT : 0);
  Line.Savings         = Savings;
  mLogSum              = 0;
  mLogReadings         = 0;
  ChargeLogAdd (&mLog, &Line);
}

/**
  Every way out of the screen: what was switched off is on again, and the log
  is stored (once, the store is flash).
**/
STATIC
VOID
LeaveScreen (
  VOID
  )
{
  mLog.Failed = ChargePowerLeave ();
  if (mLog.Count != 0) {
    gRT->SetVariable (
           CHARGE_LOG_NAME,
           &mChargeRecordGuid,
           EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
           OFFSET_OF (CHARGE_LOG, Line) + mLog.Count * sizeof (mLog.Line[0]),
           &mLog
           );
    mLog.Count = 0;
  }
}

/**
  Switch the Vita off.  Returns only if the PMIC did not act.
**/
STATIC
VOID
PowerOff (
  VOID
  )
{
  ScreenOff ();
  Leds (FALSE, FALSE, FALSE);
  if (mPmic != NULL) {
    PowerKeyClose ();
  }

  LeaveScreen ();

  // Through BatteryRuntimeDxe (port power down) and Rk806I2cPowerOffDxe
  // (DEV_OFF).
  gRT->ResetSystem (EfiResetShutdown, EFI_SUCCESS, 0, NULL);
  DEBUG ((DEBUG_ERROR, "ChargeScreen: the PMIC did not switch the board off\n"));
  Leds (FALSE, TRUE, FALSE);
}

/**
  The decision: was this start caused by a charger being plugged in?
**/
STATIC
BOOLEAN
IsChargerStart (
  VOID
  )
{
  EFI_STATUS         Status;
  RK806_BOOT_RECORD  Record;
  UINTN              Size;
  UINT32             Causes;

  Size   = sizeof (Record);
  Status = gRT->GetVariable (RK806_RECORD_NAME, &mRk806RecordGuid, NULL, &Size, &Record);
  Causes = MmioRead32 (CRU_GLBRST_ST_NCLR) & GLBRST_CAUSES;
  if (EFI_ERROR (Status) || (Size != sizeof (Record)) || (Record.Signature != RK806_RECORD_SIGNATURE)) {
    DEBUG ((DEBUG_INFO, "ChargeScreen: no RK806 boot record (%r), normal start\n", Status));
    return FALSE;
  }

  DEBUG ((
    DEBUG_INFO,
    "ChargeScreen: RK806 flags 0x%02x ON_SOURCE 0x%02x OFF_SOURCE 0x%02x, GLBRST_ST_NCLR 0x%04x\n",
    Record.Flags,
    Record.OnSource,
    Record.OffSource,
    Causes
    ));

  //
  // Rk806I2cPowerOffDxe has cleared the thermal shutdown from the causes: the
  // boot manager has to say what happened.
  //
  if ((Record.Flags & RK806_RECORD_OVERHEAT) != 0) {
    return FALSE;
  }

  if (((Record.Flags & (RK806_RECORD_PMIC_OK | RK806_RECORD_SOURCES_OK)) !=
       (RK806_RECORD_PMIC_OK | RK806_RECORD_SOURCES_OK)) ||
      ((Record.Flags & RK806_RECORD_ARMED) != 0) ||
      ((Record.OnSource & RK806_ON_VDC) == 0) ||
      ((Record.OnSource & RK806_ON_NOT_CHARGER) != 0) ||
      (Causes != 0))
  {
    return FALSE;
  }

  return TRUE;
}

/**
  Have a mode on the screen.  This runs before the consoles are connected,
  and the display driver powers the panel and sets up the scan-out only at
  the first SetMode: until then the screen is 0x0 and nothing is drawn.
**/
STATIC
VOID
PrepareScreen (
  VOID
  )
{
  EFI_STATUS  Status;

  if (mGop->Mode->Mode >= mGop->Mode->MaxMode) {
    Status = mGop->SetMode (mGop, 0);
    if (EFI_ERROR (Status)) {
      // Charging goes on in the dark, with the LEDs.
      DEBUG ((DEBUG_WARN, "ChargeScreen: no mode on the screen (%r)\n", Status));
    }
  }

  mWidth  = mGop->Mode->Info->HorizontalResolution;
  mHeight = mGop->Mode->Info->VerticalResolution;
}

/**
  No charger and an empty battery: say so and switch off.
**/
STATIC
VOID
LowBatteryOff (
  VOID
  )
{
  SCREEN_STATE  State;

  ZeroMem (&State, sizeof (State));
  Fill (0, 0, mWidth, mHeight, &mBlack);
  DrawBattery (0, 0, &mRed, &mRed);
  DrawText (L"Battery empty", StatusLineY (), 3, &mRed);
  DrawText (L"Connect a charger", HintLineY (), 2, &mGrey);
  Backlight (MIN (SetupBrightness (), CHARGE_BRIGHTNESS));
  mScreenOn = TRUE;
  Leds (FALSE, FALSE, TRUE);
  gBS->Stall (MESSAGE_MS * 1000);
  PowerOff ();
}

/**
  The charge screen.  Returns when the OS is to start.
**/
STATIC
VOID
ChargeLoop (
  VOID
  )
{
  EFI_STATUS    Status;
  EFI_EVENT     Timer;
  UINTN         Index;
  SCREEN_STATE  State;
  UINT64        Now;
  UINT64        LastWake;
  UINT64        LastPower;
  UINT64        LastKey;
  UINT64        LastBattery;
  UINT64        LastStep;
  UINT64        PressedAt;
  BOOLEAN       Pressed;
  UINT8         Events;
  BOOLEAN       Charging;
  BOOLEAN       Unplugged;
  BOOLEAN       Down;
  BOOLEAN       WasDown;
  BOOLEAN       FromLevel;
  BOOLEAN       Saved20;
  BOOLEAN       SavedFirst;
  UINT8         Exit;
  UINT8         Savings;
  UINT64        LogStart;
  UINT64        NextLine;

  Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, NULL, NULL, &Timer);
  if (EFI_ERROR (Status)) {
    return;
  }

  gBS->SetTimer (Timer, TimerPeriodic, EFI_TIMER_PERIOD_MILLISECONDS (SERVICE_PERIOD_MS));
  gBS->SetWatchdogTimer (0, 0, 0, NULL);

  ZeroMem (&State, sizeof (State));
  State.Valid = ReadBattery (&State.Battery);
  mCharger->Service (&State.Charger);
  PowerKeyEntryState ();
  PowerKeyOpen ();
  UpdateLeds (&State);
  // A key still held from before (a power-off with the charger in) has to be
  // let go first.
  WasDown    = PowerKeyDown ();
  FromLevel  = FALSE;
  Saved20    = FALSE;
  SavedFirst = FALSE;
  Exit       = CHARGE_EXIT_RUNNING;

  Now = NowMs ();
  if (!State.Valid || (State.Battery.Millivolts >= SCREEN_ON_MV)) {
    ScreenOn (&State);
  } else {
    // Below the BSP's screen-on voltage: charge in the dark until a press.
    Fill (0, 0, mWidth, mHeight, &mBlack);
    ScreenOff ();
  }

  ZeroMem (&mLog, sizeof (mLog));
  mLog.Signature = CHARGE_LOG_SIGNATURE;
  mLog.Seconds   = CHARGE_LOG_SECONDS;
  mLog.Wanted    = WantedSavings ();
  Savings        = ChargePowerEnter (mLog.Wanted & CHARGE_SAVE_ALL);
  LogStart       = NowMs ();
  NextLine       = LogStart + CHARGE_LOG_SECONDS * 1000;

  LastWake    = Now;
  LastPower   = Now;
  LastKey     = Now;
  LastBattery = Now;
  LastStep    = Now;
  PressedAt   = 0;
  Pressed     = FALSE;
  Unplugged   = FALSE;

  for ( ; ; ) {
    gBS->WaitForEvent (1, &Timer, &Index);
    Now = NowMs ();

    //
    // The charger and Power Delivery.
    //
    mCharger->Service (&State.Charger);
    if (State.Charger.ExternalPower) {
      //
      // A second way to start that does not need the power key: the charger
      // taken out for a moment (at least 300 ms, less than the 3 s that
      // switch off) and put back.
      //
      if (Unplugged) {
        Unplugged = FALSE;
        if (Now - LastPower >= 300) {
          DEBUG ((DEBUG_INFO, "ChargeScreen: charger replugged, starting\n"));
          Pressed   = TRUE;
          FromLevel = FALSE;
          Exit      = CHARGE_EXIT_REPLUG;
          PressedAt = Now - HOLD_TO_START_MS;
          LastKey   = Now - KEY_POLL_MS;
        }
      }

      LastPower = Now;
    } else if (Now - LastPower >= UNPLUG_OFF_MS) {
      DEBUG ((DEBUG_INFO, "ChargeScreen: charger removed, switching off\n"));
      if (mScreenOn) {
        State.Message      = L"Charger removed";
        State.MessageUntil = Now + MESSAGE_MS;
        DrawScreen (&State, FALSE);
        gBS->Stall (1000 * 1000);
      }

      RecordSave (CHARGE_EXIT_UNPLUGGED);
      PowerOff ();
      break;
    } else {
      Unplugged = TRUE;
    }

    //
    // A PMIC that never answers cannot report the key: do not keep the
    // user on this screen, start as usual.
    //
    if ((mKeyReads >= 100) && (mKeyErrors == mKeyReads)) {
      DEBUG ((DEBUG_WARN, "ChargeScreen: the power key cannot be read (%r), starting\n", mKeyLastStatus));
      RecordSave (CHARGE_EXIT_UNREADABLE);
      break;
    }

    //
    // The power key.
    //
    if (Now - LastKey >= KEY_POLL_MS) {
      LastKey = Now;
      Events  = PowerKeyEvents ();
      if ((Events & RK806_PWRON_FALL) != 0) {
        LastWake = Now;
        if (!mScreenOn) {
          ScreenOn (&State);
        }

        // Pressed and let go between two looks: a short press.
        Pressed   = (Events & RK806_PWRON_RISE) == 0;
        FromLevel = FALSE;
        PressedAt = Now;
      } else if (((Events & RK806_PWRON_RISE) != 0) && (PressedAt + HOLD_TO_START_MS > Now)) {
        Pressed = FALSE;
      }

      //
      // The key's level, beside the events (on the first run on the
      // handheld the events did nothing until the PMIC had been reset):
      // down for HOLD_TO_START_MS starts as well.
      //
      Down = PowerKeyDown ();
      if (Down && !WasDown) {
        LastWake = Now;
        if (!mScreenOn) {
          ScreenOn (&State);
        }

        if (!Pressed) {
          Pressed   = TRUE;
          FromLevel = TRUE;
          PressedAt = Now;
        }
      } else if (!Down && WasDown && Pressed && FromLevel) {
        Pressed = FALSE;
      }

      WasDown = Down;
      if (!SavedFirst && ((mKeyEvents != 0) || (mLevelChanges != 0))) {
        SavedFirst = TRUE;
        RecordSave (CHARGE_EXIT_RUNNING);
      }

      if (!Saved20 && (Now - mRecordStart >= 20000)) {
        Saved20 = TRUE;
        RecordSave (CHARGE_EXIT_RUNNING);
      }

      if (Pressed && (Now - PressedAt >= HOLD_TO_START_MS)) {
        Pressed = FALSE;
        State.Valid = ReadBattery (&State.Battery);
        if (State.Valid &&
            ((State.Battery.Millivolts < START_MIN_MV) || (State.Battery.Charge < START_MIN_CHARGE)))
        {
          DEBUG ((
            DEBUG_INFO,
            "ChargeScreen: too low to start (%u mV, %u.%02u %%)\n",
            State.Battery.Millivolts,
            State.Battery.Charge / 100,
            State.Battery.Charge % 100
            ));
          Exit               = CHARGE_EXIT_RUNNING;
          State.Message      = L"Too low to start, keep charging";
          State.MessageUntil = Now + MESSAGE_MS;
          LastWake           = Now;
          if (!mScreenOn) {
            ScreenOn (&State);
          } else {
            DrawScreen (&State, FALSE);
          }
        } else {
          DEBUG ((DEBUG_INFO, "ChargeScreen: power button held, starting\n"));
          if (Exit == CHARGE_EXIT_RUNNING) {
            Exit = FromLevel ? CHARGE_EXIT_KEY_LEVEL : CHARGE_EXIT_KEY_EVENT;
          }

          RecordSave (Exit);
          break;
        }
      }
    }

    //
    // The battery, the animation and the screen timeout.
    //
    if (Now - LastBattery >= BATTERY_READ_MS) {
      LastBattery = Now;
      State.Valid = ReadBattery (&State.Battery);
      UpdateLeds (&State);
      if (State.Valid) {
        mLogSum += State.Battery.Milliamps;
        mLogReadings++;
      }
    }

    if (Now >= NextLine) {
      LogLine (&State, Savings);
      if ((mLog.Wanted & CHARGE_SAVE_COMPARE) != 0) {
        if ((DivU64x32 (NextLine - LogStart, COMPARE_MS) & 1) == 0) {
          Savings = ChargePowerEnter (mLog.Wanted & CHARGE_SAVE_ALL);
        } else {
          Savings = ChargePowerLeave ();
          if ((Savings & ~CHARGE_SAVE_CPU) != 0) {
            break;      // ChargeScreenRun sees to it
          }
        }
      }

      NextLine += MultU64x32 (mLog.Seconds, 1000);
    }

    if (Now - LastStep >= ANIMATION_STEP_MS) {
      LastStep = Now;
      Charging = State.Valid && ((State.Battery.Flags & VITA_BATTERY_CHARGING) != 0);
      State.Animation = Charging ? (State.Animation + 1) % 3 : 0;
      if ((State.Message != NULL) && (Now >= State.MessageUntil)) {
        State.Message = NULL;
      }

      if (mScreenOn) {
        DrawScreen (&State, FALSE);
      }
    }

    if (mScreenOn && (Now - LastWake >= SCREEN_TIMEOUT_MS)) {
      ScreenOff ();
    }
  }

  gBS->CloseEvent (Timer);
}

STATIC
VOID
EFIAPI
ChargeScreenRun (
  IN ROCKCHIP_CHARGE_SCREEN_PROTOCOL  *This
  )
{
  EFI_STATUS                 Status;
  VITA_BATTERY_TELEMETRY_V2  Battery;
  BOOLEAN                    Online;
  BOOLEAN                    Charge;
  BOOLEAN                    Running;
  UINTN                      Low;
  UINTN                      Try;

  if (PcdGet8 (PcdChargeScreen) == 0) {
    return;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&mChargerGuid, NULL, (VOID **)&mCharger)) ||
      (mCharger->Revision < VITA_CHARGER_REVISION))
  {
    DEBUG ((DEBUG_WARN, "ChargeScreen: no charger protocol\n"));
    return;
  }

  // Read on every start, so that a note never outlives the next one.
  Running = mCharger->WasRunning ();

  Status = gBS->LocateProtocol (&gEfiGraphicsOutputProtocolGuid, NULL, (VOID **)&mGop);
  if (EFI_ERROR (Status) || (mGop->Mode == NULL) || (mGop->Mode->Info == NULL)) {
    DEBUG ((DEBUG_WARN, "ChargeScreen: no screen (%r)\n", Status));
    return;
  }

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiHiiFontProtocolGuid, NULL, (VOID **)&mFont))) {
    mFont = NULL;
  }

  //
  // A charger on the port?  The gauge may need a moment after reset. One
  // good reading without a charger settles it, unless the battery is low:
  // switching off takes three.
  //
  Online = FALSE;
  Low    = 0;
  for (Try = 0; Try < 3; Try++) {
    if (!EFI_ERROR (mCharger->ReadBattery (&Battery))) {
      Online = Online || ((Battery.Flags & VITA_BATTERY_ONLINE) != 0);
      if (Battery.Millivolts < LOW_POWER_MV) {
        Low++;
      } else {
        break;
      }
    }

    if (Online) {
      break;
    }

    MicroSecondDelay (100000);
  }

  if (!Online) {
    if (Low == 3) {
      DEBUG ((DEBUG_WARN, "ChargeScreen: no charger and the battery under %u mV, switching off\n", LOW_POWER_MV));
      mPmic = FindI2cBus (RK806_I2C_BUS);
      PrepareScreen ();
      LowBatteryOff ();
    }

    return;
  }

  // ON_SOURCE still gives the last start from off after a restart.
  Charge = !Running && IsChargerStart ();
  DEBUG ((
    DEBUG_INFO,
    "ChargeScreen: charger present, %u mV, %u %%: %a\n",
    Battery.Millivolts,
    Battery.Charge / 100,
    Charge ? "charger start, charge screen" : "normal start"
    ));
  if (!Charge) {
    return;
  }

  mPmic = FindI2cBus (RK806_I2C_BUS);
  if (mPmic == NULL) {
    DEBUG ((DEBUG_WARN, "ChargeScreen: no I2C%u for the power key, normal start\n", RK806_I2C_BUS));
    return;
  }

  PrepareScreen ();
  ChargeLoop ();
  LeaveScreen ();
  if ((mLog.Failed & ~CHARGE_SAVE_CPU) != 0) {
    //
    // Windows would find a part without power.  The start after a restart is
    // a normal one (WasRunning).  The PMIC keeps its voltages over a restart
    // and the next start raises the clocks first: with the CPU's voltages
    // still low, off instead.
    //
    if ((mLog.Failed & CHARGE_SAVE_CPU) != 0) {
      PowerOff ();
    }

    PowerKeyClose ();
    mCharger->Stop ();
    gRT->ResetSystem (EfiResetCold, EFI_SUCCESS, 0, NULL);
  }

  //
  // Back to BDS and the OS: the screen as the board library left it.
  //
  Fill (0, 0, mWidth, mHeight, &mBlack);
  Backlight (SetupBrightness ());
  mScreenOn = TRUE;
  Leds (FALSE, TRUE, FALSE);
  PowerKeyClose ();
  mCharger->Stop ();
}

STATIC ROCKCHIP_CHARGE_SCREEN_PROTOCOL  mChargeScreen = {
  ChargeScreenRun
};

EFI_STATUS
EFIAPI
ChargeScreenEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  return gBS->InstallMultipleProtocolInterfaces (
                &ImageHandle,
                &gRockchipChargeScreenProtocolGuid,
                &mChargeScreen,
                NULL
                );
}
