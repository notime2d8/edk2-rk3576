// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#define BIT0 1
#define BIT1 2
#define BIT2 4
#define BIT3 8
#define BIT4 16
#define BIT5 32
#define BIT6 64
#define BIT7 128
#include "VitaUsbPower.h"
#include "VitaUsbPort.h"
#define IN
#define OUT
#define STATIC static
#define VOID void
#define EFIAPI
#define TRUE true
#define FALSE false
#define EFI_SUCCESS 0
#define EFI_DEVICE_ERROR 1
#define EFI_NOT_READY 2
#define EFI_ERROR(x) ((x) != EFI_SUCCESS)
typedef bool BOOLEAN;
typedef unsigned int UINTN;
typedef uint8_t UINT8;
typedef uint32_t UINT32;
typedef uint64_t UINT64;
typedef int EFI_STATUS;
typedef struct { uint8_t bytes[16]; } EFI_GUID;
#include <Protocol/RockchipUsbCPark.h>
static VITA_USB_PORT_STATUS mUsbStatus = {
  VITA_USB_PORT_VERSION, VITA_USB_PORT_SOURCE, VITA_USB_PORT_OK, 1, 1
};
static UINT8 mUsbBootRole = HUSB311_ROLE_CC1;
static UINT64 mUsbAttachCounter, mUsbWatchdogCounter, mUsbLastSampleCounter, clock_ns;
static const void *mI2c = &clock_ns;
static BOOLEAN mWindows = true;

static BOOLEAN mUsbRequireUnplug, external_vbus, boost_fault, i2c_busy;
static UINT8 tcpc[256], charger[256];
static UINT64 GetPerformanceCounter(void) { return clock_ns; }
static UINT64 GetTimeInNanoSecond(UINT64 value) { return value; }
static EFI_STATUS ReadRegister(UINTN address, UINT8 reg, UINT8 *value, UINTN length) {
  if (i2c_busy) {
    return EFI_NOT_READY;
  }
  assert(reg + length <= sizeof(tcpc));
  memcpy(value, (address == HUSB311_ADDRESS ? tcpc : charger) + reg, length);
  if (address == SGM41542_ADDRESS && reg == SGM41542_FAULT) {
    charger[reg] = 0;
  }
  return EFI_SUCCESS;
}
static BOOLEAN WriteUsbPowerRegister(UINTN address, UINT8 reg, UINT8 value, UINTN length) {
  if (address == HUSB311_ADDRESS && reg == HUSB311_ALERT) {
    assert(length == 2);
    tcpc[reg] &= ~value;
  } else if (address == HUSB311_ADDRESS) {
    tcpc[reg] = value;
  } else {
    charger[reg] = value;
    if (reg == SGM41542_POWER) {
      const bool on = (value & SGM41542_OTG_ENABLE) != 0;
      assert(!on || !external_vbus);
      charger[SGM41542_STATUS] = (on && !boost_fault) ? SGM41542_BUS_OTG : 0;
      tcpc[HUSB311_POWER_STATUS] = BIT3 | ((external_vbus || (on && !boost_fault)) ? HUSB311_VBUS_PRESENT : 0);
    }
  }
  return true;
}
#include "policy.inc"

static void step(unsigned int ms) {
  clock_ns += (UINT64)ms*1000000;
  MaintainUsbPower();
}
static void expect(unsigned state, unsigned reason) {
  assert(mUsbStatus.State == state);
  assert(mUsbStatus.Reason == reason);
}

static void test_parked_handoff(void) {
  const UINT8 husb_id[] = { 0x99, 0x2E, 0x11, 0x03 };
  memcpy(tcpc + HUSB311_ID, husb_id, sizeof(husb_id));
  charger[SGM41542_PART_ID] = SGM41542_PART_VALUE;
  tcpc[HUSB311_ROLE_CTRL] = HUSB311_ROLE_RD;
  tcpc[HUSB311_POWER_STATUS] = BIT3;
  assert(mUsbPark.CanPark());

  tcpc[HUSB311_POWER_STATUS] |= HUSB311_VBUS_PRESENT;
  assert(!mUsbPark.Handoff(false));
  tcpc[HUSB311_POWER_STATUS] = BIT3;
  charger[SGM41542_POWER] = SGM41542_OTG_ENABLE;
  assert(!mUsbPark.Handoff(false));
  charger[SGM41542_POWER] = 0;

  assert(mUsbPark.Handoff(true));
  assert(mUsbBootRole == HUSB311_ROLE_CC2 && mUsbStatus.BootCc == 2);
  assert(tcpc[HUSB311_TCPC_CTRL] & HUSB311_PLUG_REVERSE);
  assert(mUsbPark.Handoff(false));
  expect(VITA_USB_PORT_SINK, VITA_USB_PORT_OK);
  assert(mUsbBootRole == HUSB311_ROLE_CC1 && mUsbStatus.BootCc == 1);
  assert(!(tcpc[HUSB311_TCPC_CTRL] & HUSB311_PLUG_REVERSE));
  assert(!(charger[SGM41542_POWER] & SGM41542_OTG_ENABLE));
  assert(tcpc[HUSB311_ROLE_CTRL] == HUSB311_ROLE_RD);
  puts("Passed parked handoff and VBUS interlock simulations.");
}

int main(void) {
  test_parked_handoff();
  mUsbStatus.State = VITA_USB_PORT_SOURCE;
  tcpc[HUSB311_CC_STATUS] = HUSB311_CC_RD;
  tcpc[HUSB311_ROLE_CTRL] = HUSB311_ROLE_CC1;
  WriteUsbPowerRegister(SGM41542_ADDRESS,SGM41542_POWER,SGM41542_OTG_ENABLE,1);
  for (int i=0; i<1200; ++i) {
    step(250);
    expect(VITA_USB_PORT_SOURCE,VITA_USB_PORT_OK);
  }
  assert(mUsbStatus.Refreshes == 31);
  i2c_busy = true;
  step(250);
  step(250);
  expect(VITA_USB_PORT_SOURCE,VITA_USB_PORT_OK);
  assert(mUsbStatus.Refreshes == 31);
  i2c_busy = false;
  step(250);
  expect(VITA_USB_PORT_SOURCE,VITA_USB_PORT_OK);

  tcpc[HUSB311_POWER_STATUS] &= ~HUSB311_VBUS_PRESENT;
  charger[SGM41542_STATUS] = 0;
  charger[SGM41542_FAULT] = SGM41542_WD_FAULT;
  step(250);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_WATCHDOG);
  assert(!mUsbRequireUnplug);
  step(1000);
  step(250);
  step(250);
  step(250);
  expect(VITA_USB_PORT_SOURCE,VITA_USB_PORT_OK);
  tcpc[HUSB311_ALERT] = HUSB311_CC_CHANGED;
  step(250);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_CC_CHANGED);
  assert(!(charger[SGM41542_POWER] & SGM41542_OTG_ENABLE));
  step(1000);
  expect(VITA_USB_PORT_WAIT_RD,VITA_USB_PORT_CC_CHANGED);
  step(250);
  expect(VITA_USB_PORT_QUALIFY,VITA_USB_PORT_CC_CHANGED);
  step(250);
  expect(VITA_USB_PORT_VERIFY,VITA_USB_PORT_CC_CHANGED);
  step(250);
  expect(VITA_USB_PORT_SOURCE,VITA_USB_PORT_OK);
  tcpc[HUSB311_CC_STATUS] = 0;
  step(250);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_CC_CHANGED);
  external_vbus = true;
  tcpc[HUSB311_POWER_STATUS] |= HUSB311_VBUS_PRESENT;
  step(3000);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_EXTERNAL_VBUS);
  assert(!(charger[SGM41542_POWER] & SGM41542_OTG_ENABLE));
  // A charger indication from either chip must inhibit boost.
  tcpc[HUSB311_POWER_STATUS] &= ~HUSB311_VBUS_PRESENT;
  charger[SGM41542_INPUT_STATUS] = SGM41542_VBUS_GOOD;
  step(1000);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_EXTERNAL_VBUS);
  assert(!(charger[SGM41542_POWER] & SGM41542_OTG_ENABLE));
  external_vbus = false;
  charger[SGM41542_INPUT_STATUS] = 0;
  tcpc[HUSB311_CC_STATUS] = HUSB311_CC_RD << 2;
  step(250);
  step(1000);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_WRONG_CC);
  tcpc[HUSB311_CC_STATUS] = HUSB311_CC_RD;
  step(1000);
  step(250);
  boost_fault = true;
  charger[SGM41542_FAULT] = SGM41542_BOOST_FAULT | SGM41542_WD_FAULT;
  step(250);
  step(250);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_BOOST_FAULT);
  assert(mUsbRequireUnplug);
  assert(!(charger[SGM41542_POWER] & SGM41542_OTG_ENABLE));
  step(1000);
  step(1000);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_BOOST_FAULT);
  assert(!(charger[SGM41542_POWER] & SGM41542_OTG_ENABLE));
  boost_fault = false;
  tcpc[HUSB311_CC_STATUS] = 0;
  step(1000);
  step(1000);
  assert(!mUsbRequireUnplug);
  tcpc[HUSB311_CC_STATUS] = HUSB311_CC_RD;
  step(1000);
  step(250);
  step(250);
  step(250);
  expect(VITA_USB_PORT_SOURCE,VITA_USB_PORT_OK);
  i2c_busy = true;
  step(1000);
  expect(VITA_USB_PORT_SINK,VITA_USB_PORT_IO_ERROR);
  i2c_busy = false;
  step(250);
  assert(!(charger[SGM41542_POWER] & SGM41542_OTG_ENABLE));
  puts("Passed watchdog refresh and recovery, transient/persistent I2C contention, CC requalification, external VBUS, reversed plug, boost-fault latch and unplug recovery simulations.");
}
