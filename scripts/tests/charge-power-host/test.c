/** @file
  What the charge screen switches off comes back exactly as it was, in an
  order the hardware allows, also when a step fails (ChargePower.c, compiled
  unchanged over made-up hardware); and the log keeps any length of time
  (ChargeLog.h).

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <stdio.h>
#include <string.h>

/* The real header brings U-Boot's types along, which clash with the PC's. */
#define _ROCKCHIP_CRTC_PROTOCOL_H_
typedef struct _ROCKCHIP_CRTC_PROTOCOL  ROCKCHIP_CRTC_PROTOCOL;
struct _ROCKCHIP_CRTC_PROTOCOL {
  EFI_STATUS (EFIAPI *ScanOut)(ROCKCHIP_CRTC_PROTOCOL *This, BOOLEAN On);
};
EFI_GUID  gArmScmiClock2ProtocolGuid = { 1 };
EFI_GUID  gRockchipCrtcProtocolGuid  = { 2 };

#include "ChargePower.c"
#include "ChargeLog.h"

static int  mFailed;

static void Check (int Ok, const char *What) {
  printf ("%s %s\n", Ok ? "ok  " : "FAIL", What);
  mFailed += !Ok;
}

/* ---- The chip: hiword registers, two power domains, two QoS blocks. ---- */

#define CRU   0x27200000UL
#define CRU_SIZE  0x30000

typedef struct {
  UINT32  Cru[CRU_SIZE / 4];
  UINT32  Req, Ungate, Pwr;
  UINT32  Qos[2][8];
  UINT64  Hz[2];                /* A72, A53 */
  UINT8   Vsel[2];
  int     ScanOut;
} CHIP;

static CHIP  mChip;
static int   mBad;              /* an access the hardware would not survive */
static int   mStuckBus, mStuckPower, mFailPmicWrites, mFailRateSet;

static const struct { UINT32 Pwr, State, Idle; UINTN Gate; UINT32 Gates; UINTN Qos; } mPd[2] = {
  { BIT9, BIT25, BIT0, CRU + 0x800 + 69 * 4, 0x10A, 0x27F05000 },
  { BIT4, BIT20, BIT6, CRU + 0x800 + 45 * 4, 0x30F, 0x27F0C000 },
};

static int DomainIsOn (int i) { return !(mChip.Pwr & mPd[i].Pwr); }
static int Clocked (int i) { return !(mChip.Cru[(mPd[i].Gate - CRU) / 4] & mPd[i].Gates); }

static UINT32 *Qos (UINTN Address) {
  for (int i = 0; i < 2; i++) {
    if ((Address >= mPd[i].Qos) && (Address < mPd[i].Qos + 0x20)) {
      mBad += !DomainIsOn (i) || !Clocked (i) || (mChip.Req & mPd[i].Idle);
      return &mChip.Qos[i][(Address - mPd[i].Qos) / 4];
    }
  }
  return NULL;
}

UINT32 EFIAPI MmioRead32 (IN UINTN Address) {
  UINT32  Value = 0;

  if ((Address >= CRU) && (Address < CRU + CRU_SIZE)) return mChip.Cru[(Address - CRU) / 4];
  if (Qos (Address)) return *Qos (Address);
  switch (Address) {
    case PMU_REQ0: return mChip.Req;
    case PMU_ACK0:
    case PMU_IDLE0: return mStuckBus ? 0 : mChip.Req;
    case PMU_STATUS0:
      for (int i = 0; i < 2; i++) Value |= DomainIsOn (i) ? 0 : mPd[i].State;
      return Value;
    case PMU_REPAIR0:
      for (int i = 0; i < 2; i++) Value |= (DomainIsOn (i) && !mStuckPower) ? mPd[i].State : 0;
      return Value;
  }
  mBad++;
  return 0;
}

static UINT32 Hiword (UINT32 Old, UINT32 Value) {
  return (Old & ~(Value >> 16)) | (Value & (Value >> 16) & 0xFFFF);
}

UINT32 EFIAPI MmioWrite32 (IN UINTN Address, IN UINT32 Value) {
  if ((Address >= CRU) && (Address < CRU + CRU_SIZE)) {
    UINT32  *Reg = &mChip.Cru[(Address - CRU) / 4];
    *Reg = Hiword (*Reg, Value);
  } else if (Qos (Address)) {
    *Qos (Address) = Value;
  } else if (Address == PMU_CLK_UNGATE) {
    mChip.Ungate = Hiword (mChip.Ungate, Value);
  } else if ((Address == PMU_REQ0) || (Address == PMU_PWR_CON1)) {
    /* A transition wants the clocks, and power off wants an idle bus. */
    for (int i = 0; i < 2; i++) {
      UINT32  Bit = (Address == PMU_REQ0) ? mPd[i].Idle : mPd[i].Pwr;
      if ((Value >> 16) & Bit) {
        mBad += !Clocked (i) || !(mChip.Ungate & mPd[i].Idle);
        mBad += (Address == PMU_PWR_CON1) && (Value & Bit) && !(mChip.Req & mPd[i].Idle);
        mBad += (Address == PMU_REQ0) && !(Value & Bit) && !DomainIsOn (i);
        if ((Address == PMU_PWR_CON1) && (Value & Bit)) memset (&mChip.Qos[i][2], 0xEE, 20);
      }
    }
    if (Address == PMU_REQ0) mChip.Req = Hiword (mChip.Req, Value);
    else mChip.Pwr = Hiword (mChip.Pwr, Value);
  } else {
    mBad++;
  }
  return Value;
}

UINTN EFIAPI MicroSecondDelay (IN UINTN Us) { return Us; }

/* ---- Clocks and voltages: 1416 MHz at most below the starting voltage. ---- */

static const UINT8  mStartVsel[2] = { 68, 64 };

static void VoltageCheck (void) {
  for (int i = 0; i < 2; i++) mBad += (mChip.Hz[i] > 1416000000ULL) && (mChip.Vsel[i] < mStartVsel[i]);
}

static EFI_STATUS EFIAPI RateGet (SCMI_CLOCK2_PROTOCOL *This, UINT32 Id, UINT64 *Rate) {
  *Rate = mChip.Hz[Id == SCMI_ARMCLK_L];
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI RateSet (SCMI_CLOCK2_PROTOCOL *This, UINT32 Id, UINT64 Rate) {
  if (mFailRateSet) return EFI_DEVICE_ERROR;
  mChip.Hz[Id == SCMI_ARMCLK_L] = Rate;
  VoltageCheck ();
  return EFI_SUCCESS;
}

EFI_STATUS PmicRead (UINT8 Register, UINT8 *Value) {
  *Value = mChip.Vsel[Register == 0x1C];
  return EFI_SUCCESS;
}

EFI_STATUS PmicWrite (UINT8 Register, UINT8 Value) {
  if (mFailPmicWrites > 0) { mFailPmicWrites--; return EFI_DEVICE_ERROR; }
  mChip.Vsel[Register == 0x1C] = Value;
  VoltageCheck ();
  return EFI_SUCCESS;
}

static EFI_STATUS EFIAPI ScanOut (ROCKCHIP_CRTC_PROTOCOL *This, BOOLEAN On) {
  mChip.ScanOut = On;
  return EFI_SUCCESS;
}

static SCMI_CLOCK2_PROTOCOL    mScmi = { .RateGet = RateGet, .RateSet = RateSet };
static ROCKCHIP_CRTC_PROTOCOL  mPort = { .ScanOut = ScanOut };

static EFI_STATUS EFIAPI Locate (EFI_GUID *Guid, VOID *Registration, VOID **Interface) {
  *Interface = (Guid == &gArmScmiClock2ProtocolGuid) ? (VOID *)&mScmi : (VOID *)&mPort;
  return EFI_SUCCESS;
}

static EFI_BOOT_SERVICES  mBs = { .LocateProtocol = Locate };
EFI_BOOT_SERVICES         *gBS = &mBs;

static CHIP  mStart;

static void PowerUp (void) {
  memset (&mChip, 0, sizeof (mChip));
  for (int i = 0; i < CRU_SIZE / 4; i++) mChip.Cru[i] = (i * 2654435761u >> 9) & 0xFFFF;
  mChip.Cru[(mPd[0].Gate - CRU) / 4] = 0x0004;
  mChip.Cru[(mPd[1].Gate - CRU) / 4] = 0x0030;
  for (int i = 0; i < 16; i++) mChip.Qos[i / 8][i % 8] = 0x100 + i;
  mChip.Hz[0]   = 2208000000ULL;
  mChip.Hz[1]   = 2016000000ULL;
  mChip.Vsel[0] = mStartVsel[0];
  mChip.Vsel[1] = mStartVsel[1];
  mChip.ScanOut = 1;
  mStart        = mChip;
  mActive = 0;
  mLit = FALSE;
  mScanOutOff = FALSE;
  for (int i = 0; i < 2; i++) mClusters[i].Hz = mClusters[i].Vsel = 0;
  mBad = mStuckBus = mStuckPower = mFailPmicWrites = mFailRateSet = 0;
}

static int Same (void) { return !memcmp (&mStart, &mChip, sizeof (mChip)); }

int main (void) {
  UINT8            Left;
  CHARGE_LOG       Log;
  CHARGE_LOG_LINE  Line;
  UINT32           Seconds;

  PowerUp ();
  Check (ChargePowerEnter (CHARGE_SAVE_ALL) == CHARGE_SAVE_ALL, "everything goes off");
  Check (!DomainIsOn (0) && !DomainIsOn (1) && !mChip.ScanOut, "GPU, decoder and scan-out are off");
  Check ((mChip.Hz[0] == CPU_DARK_HZ) && (mChip.Hz[1] == CPU_DARK_HZ) && (mChip.Vsel[0] == 34) && (mChip.Vsel[1] == 34),
         "408 MHz at 712.5 mV");
  ChargePowerScreen (TRUE);
  Check (mChip.ScanOut && (mChip.Hz[1] == CPU_LIT_HZ), "a key: scan-out on, the A53 faster");
  ChargePowerScreen (FALSE);
  Check (!mChip.ScanOut && (mChip.Hz[1] == CPU_DARK_HZ), "dark again");
  Check ((ChargePowerLeave () == 0) && Same (), "everything is back as it was, from the dark");
  Check ((ChargePowerLeave () == 0) && Same (), "a second way out changes nothing");
  ChargePowerEnter (CHARGE_SAVE_ALL);
  ChargePowerScreen (TRUE);
  Check ((ChargePowerLeave () == 0) && Same (), "and from the lit screen");
  Check (mBad == 0, "no access or voltage the hardware would not take");

  for (UINT8 Mask = 0; Mask <= CHARGE_SAVE_ALL; Mask++) {
    PowerUp ();
    Left = (ChargePowerEnter (Mask) != Mask) || ChargePowerLeave () || !Same () || mBad;
    if (Left) break;
  }
  Check (!Left, "each saving alone and every combination");

  PowerUp ();
  mStuckBus = 1;
  Check (ChargePowerEnter (CHARGE_SAVE_GPU | CHARGE_SAVE_VDEC) == 0 && Same (), "a bus that never gets idle: the domain stays on");

  PowerUp ();
  ChargePowerEnter (CHARGE_SAVE_ALL);
  mStuckPower = 1;
  Check (ChargePowerLeave () == (CHARGE_SAVE_GPU | CHARGE_SAVE_VDEC), "a domain that does not come back is reported");
  mStuckPower = 0;
  Check ((ChargePowerLeave () == 0) && Same (), "and comes back at the next try");

  PowerUp ();
  ChargePowerEnter (CHARGE_SAVE_ALL);
  mFailPmicWrites = 2;
  Check ((ChargePowerLeave () == 0) && Same () && !mBad, "two failed voltage writes are repeated");
  ChargePowerEnter (CHARGE_SAVE_ALL);
  mFailPmicWrites = 99;
  Check ((ChargePowerLeave () == CHARGE_SAVE_CPU) && !mBad, "no voltage, no clock");

  PowerUp ();
  mFailRateSet = 1;
  ChargePowerEnter (CHARGE_SAVE_CPU);
  Check (!mBad && (mChip.Vsel[0] == mStartVsel[0]) && (mChip.Vsel[1] == mStartVsel[1]), "a clock that stays fast keeps its voltage");

  memset (&Log, 0, sizeof (Log));
  memset (&Line, 0, sizeof (Line));
  Log.Seconds = CHARGE_LOG_SECONDS;
  Seconds     = 0;
  while (Seconds < 16 * 3600) {
    Seconds       += Log.Seconds;
    Line.Charge    = (UINT16)(Seconds / 60);
    Line.Milliamps = 1000;
    ChargeLogAdd (&Log, &Line);
  }
  for (Left = 0, Seconds = 1; Seconds <= Log.Count; Seconds++) {
    Left |= (Log.Line[Seconds - 1].Charge != Seconds * Log.Seconds / 60) || (Log.Line[Seconds - 1].Milliamps != 1000);
  }
  Check (!Left && (Log.Count < CHARGE_LOG_LINES), "16 hours fit, evenly spaced");

  return mFailed != 0;
}
