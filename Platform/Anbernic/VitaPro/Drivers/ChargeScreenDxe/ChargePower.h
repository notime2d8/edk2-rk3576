// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// What the charge screen switches off while it runs (ChargePower.c).

#ifndef CHARGE_POWER_H_
#define CHARGE_POWER_H_

// The savings, one bit each; also the value of the ChargeScreenSave variable.
#define CHARGE_SAVE_CPU       BIT0    // both clusters slow, at the lowest voltage
#define CHARGE_SAVE_GPU       BIT1    // the GPU's power domain off
#define CHARGE_SAVE_VDEC      BIT2    // the video decoder's power domain off
#define CHARGE_SAVE_CLOCKS    BIT3    // the clocks nobody uses, as under Windows
#define CHARGE_SAVE_SCANOUT   BIT4    // no reading of the frame buffer while the screen is dark
#define CHARGE_SAVE_ALL       0x1FU
#define CHARGE_SAVE_COMPARE   BIT7    // a measurement: 8 minutes with, 8 minutes without

// The RK806 (ChargeScreenDxe.c).
EFI_STATUS
PmicRead (
  IN  UINT8  Register,
  OUT UINT8  *Value
  );

EFI_STATUS
PmicWrite (
  IN UINT8  Register,
  IN UINT8  Value
  );

/**
  Switch off what Mask names.  A part that does not follow stays on.
  Returns the savings now in force.
**/
UINT8
ChargePowerEnter (
  IN UINT8  Mask
  );

/**
  Everything ChargePowerEnter switched off is on again, with the clocks and
  voltages it found.  To be called on every way out; harmless when nothing is
  off.  Returns the savings that could not be taken back.  CHARGE_SAVE_CPU
  among them means slow but safe clocks, which an OS can start with; a power
  domain has to be there before an OS starts.
**/
UINT8
ChargePowerLeave (
  VOID
  );

/**
  The screen is about to be lit, or has gone dark.
**/
VOID
ChargePowerScreen (
  IN BOOLEAN  Lit
  );

#endif
