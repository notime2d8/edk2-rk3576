/** @file
 *
 *  What the charge screen switches off, so that more of a small charger's
 *  power reaches the battery.  Every part is put back by ChargePowerLeave:
 *
 *    CPU      both clusters to 408 MHz (the A53 to 1416 MHz while the screen
 *             is lit, for drawing), then BUCK1 (A72) and BUCK3 (A53) to
 *             712.5 mV.  vitacpufreq uses the same points under Windows.
 *             Back: each rail as it was and read back, then the clock.
 *    GPU,     the power domain off as Linux does it (pm-domains.c): QoS
 *    VDEC     registers saved, bus idle, power off, clocks gated.  Nothing in
 *             the firmware uses either after RK3576Dxe has powered them for
 *             Windows.  Back: the reverse.
 *    CLOCKS   the gates of VitaUnusedClocks.h.  Back: each gate as it was.
 *    SCANOUT  the display controller stops reading the frame buffer while the
 *             backlight is off.  The panel's link goes on, black.
 *
 *  Left alone: the panel and its link (a new start of both would be the only
 *  way back), the Wi-Fi card (its PCIe link would have to be trained again),
 *  the RAM's clock, the USB-C port and everything about charging.
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/ArmScmiClock2Protocol.h>
#include <Protocol/RockchipCrtcProtocol.h>
#include <ScmiDefinitions.h>
#include <Soc.h>

#include "../../Include/VitaUnusedClocks.h"
#include "ChargePower.h"

//
// CPU (selector: 500 mV + 6.25 mV a step, CpuMaxFreq.c).
//
#define RK806_BUCK1_ON_VSEL  0x1A
#define RK806_BUCK3_ON_VSEL  0x1C
#define VSEL_LOW             34       // 712.5 mV
#define VSEL_HIGHEST         72       // 950 mV, the rails' limit in the device tree
#define CPU_DARK_HZ          408000000ULL
#define CPU_LIT_HZ           1416000000ULL
#define RAIL_SETTLE_US       1000
#define TRIES                3

typedef struct {
  UINT32     Clock;
  UINT8      VselRegister;
  UINT64     Hz;            // before, 0: not lowered
  UINT8      Vsel;          // before, 0: not lowered
} CPU_CLUSTER;

STATIC CPU_CLUSTER  mClusters[] = {
  { SCMI_ARMCLK_B, RK806_BUCK1_ON_VSEL, 0, 0 },
  { SCMI_ARMCLK_L, RK806_BUCK3_ON_VSEL, 0, 0 },
};

#define LITTLE  1

STATIC SCMI_CLOCK2_PROTOCOL  *mClock;

//
// Power domains (registers and bits as in RK3576Dxe's Gpu.c and Vdec.c).
//
#define PMU_BASE        0x27380000UL
#define PMU_REQ0        (PMU_BASE + 0x110)
#define PMU_ACK0        (PMU_BASE + 0x120)
#define PMU_IDLE0       (PMU_BASE + 0x128)
#define PMU_CLK_UNGATE  (PMU_BASE + 0x140)
#define PMU_PWR_CON1    (PMU_BASE + 0x214)
#define PMU_STATUS0     (PMU_BASE + 0x230)
#define PMU_REPAIR0     (PMU_BASE + 0x570)
#define QOS_FIRST       0x08      // priority, mode, bandwidth, saturation, extcontrol
#define QOS_COUNT       5

typedef struct {
  UINT8      Saving;
  UINT32     PowerBit;            // PWR_CON1, 1: off
  UINT32     StateBit;            // STATUS0 (1: off) and REPAIR0 (1: on)
  UINT32     IdleBit;             // REQ0, ACK0, IDLE0 and CLK_UNGATE
  UINTN      GateRegister;
  UINT32     Gates;
  UINTN      Qos;
  UINT32     SavedGates;
  UINT32     SavedQos[QOS_COUNT];
} POWER_DOMAIN;

STATIC POWER_DOMAIN  mDomains[] = {
  { CHARGE_SAVE_GPU,  BIT9, BIT25, BIT0, CRU_CLKGATE_CON (69), BIT1 | BIT3 | BIT8,                      0x27F05000UL, 0, { 0 } },
  { CHARGE_SAVE_VDEC, BIT4, BIT20, BIT6, CRU_CLKGATE_CON (45), BIT0 | BIT1 | BIT2 | BIT3 | BIT8 | BIT9, 0x27F0C000UL, 0, { 0 } },
};

STATIC UINT16                   mSavedClockGates[ARRAY_SIZE (mUnusedClockGates)];
STATIC ROCKCHIP_CRTC_PROTOCOL  *mCrtc;
STATIC BOOLEAN                  mScanOutOff;
STATIC BOOLEAN                  mLit;
STATIC UINT8                    mActive;

STATIC
VOID
HiwordWrite (
  IN UINTN   Address,
  IN UINT32  Mask,
  IN UINT32  Value
  )
{
  MmioWrite32 (Address, (Mask << 16) | Value);
}

STATIC
BOOLEAN
PollBits (
  IN UINTN   Address,
  IN UINT32  Mask,
  IN UINT32  Want
  )
{
  UINTN  Retry;

  for (Retry = 0; Retry < 1000; Retry++) {
    if ((MmioRead32 (Address) & Mask) == Want) {
      return TRUE;
    }

    MicroSecondDelay (100);
  }

  return FALSE;
}

STATIC
BOOLEAN
DomainOn (
  IN POWER_DOMAIN  *Domain
  )
{
  UINTN    Index;
  BOOLEAN  On;

  HiwordWrite (Domain->GateRegister, Domain->Gates, 0);
  HiwordWrite (PMU_CLK_UNGATE, Domain->IdleBit, Domain->IdleBit);
  HiwordWrite (PMU_PWR_CON1, Domain->PowerBit, 0);
  On = PollBits (PMU_STATUS0, Domain->StateBit, 0) &&
       PollBits (PMU_REPAIR0, Domain->StateBit, Domain->StateBit);
  if (On) {
    HiwordWrite (PMU_REQ0, Domain->IdleBit, 0);
    On = PollBits (PMU_ACK0, Domain->IdleBit, 0) &&
         PollBits (PMU_IDLE0, Domain->IdleBit, 0);
  }

  if (On) {
    // A QoS access sooner than this is an SError (Npu.c).
    MicroSecondDelay (15);
    for (Index = 0; Index < QOS_COUNT; Index++) {
      MmioWrite32 (Domain->Qos + QOS_FIRST + Index * 4, Domain->SavedQos[Index]);
    }
  }

  HiwordWrite (PMU_CLK_UNGATE, Domain->IdleBit, 0);
  if (On) {
    HiwordWrite (Domain->GateRegister, Domain->Gates, Domain->SavedGates);
  }

  return On;
}

/**
  FALSE: the domain is as it was, on or off.
**/
STATIC
BOOLEAN
DomainOff (
  IN POWER_DOMAIN  *Domain
  )
{
  UINTN  Index;

  if (((MmioRead32 (PMU_REPAIR0) & Domain->StateBit) == 0) ||
      ((MmioRead32 (PMU_IDLE0) & Domain->IdleBit) != 0))
  {
    return FALSE;     // off already, or its bus is: nothing to save
  }

  Domain->SavedGates = MmioRead32 (Domain->GateRegister) & Domain->Gates;
  HiwordWrite (Domain->GateRegister, Domain->Gates, 0);
  HiwordWrite (PMU_CLK_UNGATE, Domain->IdleBit, Domain->IdleBit);
  for (Index = 0; Index < QOS_COUNT; Index++) {
    Domain->SavedQos[Index] = MmioRead32 (Domain->Qos + QOS_FIRST + Index * 4);
  }

  HiwordWrite (PMU_REQ0, Domain->IdleBit, Domain->IdleBit);
  if (!PollBits (PMU_ACK0, Domain->IdleBit, Domain->IdleBit) ||
      !PollBits (PMU_IDLE0, Domain->IdleBit, Domain->IdleBit))
  {
    DEBUG ((DEBUG_WARN, "ChargeScreen: domain 0x%x: the bus is not idle, left on\n", Domain->PowerBit));
    HiwordWrite (PMU_REQ0, Domain->IdleBit, 0);
    HiwordWrite (PMU_CLK_UNGATE, Domain->IdleBit, 0);
    HiwordWrite (Domain->GateRegister, Domain->Gates, Domain->SavedGates);
    return FALSE;
  }

  HiwordWrite (PMU_PWR_CON1, Domain->PowerBit, Domain->PowerBit);
  if (!PollBits (PMU_REPAIR0, Domain->StateBit, 0)) {
    DEBUG ((DEBUG_WARN, "ChargeScreen: domain 0x%x stays on\n", Domain->PowerBit));
  }

  HiwordWrite (PMU_CLK_UNGATE, Domain->IdleBit, 0);
  HiwordWrite (Domain->GateRegister, Domain->Gates, Domain->Gates);
  return TRUE;        // DomainOn puts it back from any state after the switch
}

STATIC
BOOLEAN
CpuSlow (
  VOID
  )
{
  CPU_CLUSTER  *Cluster;
  UINTN        Index;
  UINT64       Hz;
  UINT64       Now;
  UINT8        Vsel;
  BOOLEAN      Any;

  if ((mClock == NULL) &&
      EFI_ERROR (gBS->LocateProtocol (&gArmScmiClock2ProtocolGuid, NULL, (VOID **)&mClock)))
  {
    mClock = NULL;
    return FALSE;
  }

  Any = FALSE;
  for (Index = 0; Index < ARRAY_SIZE (mClusters); Index++) {
    Cluster = &mClusters[Index];
    if ((Cluster->Hz != 0) || (Cluster->Vsel != 0) ||
        EFI_ERROR (mClock->RateGet (mClock, Cluster->Clock, &Hz)) || (Hz <= CPU_LIT_HZ))
    {
      continue;
    }

    // From here on ChargePowerLeave sets the clock again, whatever happens.
    Cluster->Hz = Hz;
    Any         = TRUE;
    if (EFI_ERROR (mClock->RateSet (mClock, Cluster->Clock, CPU_DARK_HZ)) ||
        EFI_ERROR (mClock->RateGet (mClock, Cluster->Clock, &Now)) || (Now > CPU_LIT_HZ))
    {
      continue;       // still fast: the voltage stays
    }

    if (!EFI_ERROR (PmicRead (Cluster->VselRegister, &Vsel)) &&
        (Vsel > VSEL_LOW) && (Vsel <= VSEL_HIGHEST))
    {
      Cluster->Vsel = Vsel;
      PmicWrite (Cluster->VselRegister, VSEL_LOW);
    }
  }

  return Any;
}

STATIC
BOOLEAN
CpuFast (
  VOID
  )
{
  CPU_CLUSTER  *Cluster;
  UINTN        Index;
  UINTN        Try;
  UINT8        Vsel;
  BOOLEAN      Ok;

  Ok = TRUE;
  for (Index = 0; Index < ARRAY_SIZE (mClusters); Index++) {
    Cluster = &mClusters[Index];
    if (Cluster->Vsel != 0) {
      for (Try = 0; Try < TRIES; Try++) {
        if (!EFI_ERROR (PmicWrite (Cluster->VselRegister, Cluster->Vsel)) &&
            !EFI_ERROR (PmicRead (Cluster->VselRegister, &Vsel)) && (Vsel == Cluster->Vsel))
        {
          break;
        }
      }

      if (Try == TRIES) {
        Ok = FALSE;     // the clock stays low with the voltage
        continue;
      }

      MicroSecondDelay (RAIL_SETTLE_US);
      Cluster->Vsel = 0;
    }

    if (Cluster->Hz != 0) {
      if (EFI_ERROR (mClock->RateSet (mClock, Cluster->Clock, Cluster->Hz))) {
        Ok = FALSE;
        continue;
      }

      Cluster->Hz = 0;
    }
  }

  return Ok;
}

VOID
ChargePowerScreen (
  IN BOOLEAN  Lit
  )
{
  mLit = Lit;
  if (((mActive & CHARGE_SAVE_CPU) != 0) && (mClusters[LITTLE].Hz != 0)) {
    mClock->RateSet (mClock, mClusters[LITTLE].Clock, Lit ? CPU_LIT_HZ : CPU_DARK_HZ);
  }

  if (Lit && mScanOutOff) {
    mCrtc->ScanOut (mCrtc, TRUE);
    mScanOutOff = FALSE;
    MicroSecondDelay (20000);     // from the next frame on
  } else if (!Lit && !mScanOutOff && ((mActive & CHARGE_SAVE_SCANOUT) != 0)) {
    mScanOutOff = !EFI_ERROR (mCrtc->ScanOut (mCrtc, FALSE));
  }
}

UINT8
ChargePowerEnter (
  IN UINT8  Mask
  )
{
  UINTN  Index;

  if (mActive != 0) {
    return mActive;
  }

  for (Index = 0; Index < ARRAY_SIZE (mDomains); Index++) {
    if (((Mask & mDomains[Index].Saving) != 0) && DomainOff (&mDomains[Index])) {
      mActive |= mDomains[Index].Saving;
    }
  }

  if ((Mask & CHARGE_SAVE_CLOCKS) != 0) {
    for (Index = 0; Index < ARRAY_SIZE (mUnusedClockGates); Index++) {
      mSavedClockGates[Index] = (UINT16)(MmioRead32 (mUnusedClockGates[Index].Register) & mUnusedClockGates[Index].Gates);
      HiwordWrite (mUnusedClockGates[Index].Register, mUnusedClockGates[Index].Gates, mUnusedClockGates[Index].Gates);
    }

    mActive |= CHARGE_SAVE_CLOCKS;
  }

  if (((Mask & CHARGE_SAVE_CPU) != 0) && CpuSlow ()) {
    mActive |= CHARGE_SAVE_CPU;
  }

  if (((Mask & CHARGE_SAVE_SCANOUT) != 0) &&
      !EFI_ERROR (gBS->LocateProtocol (&gRockchipCrtcProtocolGuid, NULL, (VOID **)&mCrtc)) &&
      (mCrtc->ScanOut != NULL))
  {
    mActive |= CHARGE_SAVE_SCANOUT;
  }

  ChargePowerScreen (mLit);
  return mActive;
}

UINT8
ChargePowerLeave (
  VOID
  )
{
  UINTN    Index;
  UINTN    Try;
  BOOLEAN  Lit;

  if (((mActive & CHARGE_SAVE_CPU) != 0) && CpuFast ()) {
    mActive &= (UINT8) ~CHARGE_SAVE_CPU;
  }

  if ((mActive & CHARGE_SAVE_CLOCKS) != 0) {
    for (Index = 0; Index < ARRAY_SIZE (mUnusedClockGates); Index++) {
      HiwordWrite (mUnusedClockGates[Index].Register, mUnusedClockGates[Index].Gates, mSavedClockGates[Index]);
    }

    mActive &= (UINT8) ~CHARGE_SAVE_CLOCKS;
  }

  for (Index = 0; Index < ARRAY_SIZE (mDomains); Index++) {
    for (Try = 0; ((mActive & mDomains[Index].Saving) != 0) && (Try < TRIES); Try++) {
      if (DomainOn (&mDomains[Index])) {
        mActive &= (UINT8) ~mDomains[Index].Saving;
      }
    }
  }

  if ((mActive & CHARGE_SAVE_SCANOUT) != 0) {
    Lit = mLit;
    if (mScanOutOff) {
      ChargePowerScreen (TRUE);
    }

    mLit     = Lit;
    mActive &= (UINT8) ~CHARGE_SAVE_SCANOUT;
  }

  if (mActive != 0) {
    DEBUG ((DEBUG_ERROR, "ChargeScreen: savings 0x%02x could not be taken back\n", mActive));
  }

  return mActive;
}
