/** @file
 *
 *  RK3576 "CPU Maximum Frequency" = Max: raise the two CPU rails on the
 *  RK806, then the two cluster clocks, to mainline's top operating points.
 *
 *  What is set, and where every number comes from
 *  ----------------------------------------------
 *
 *    cluster   rail                     RK806    rate       voltage
 *    A72 (B)   vdd_cpu_big_s0, BUCK1    0x1A     2208 MHz   925.0 mV
 *    A53 (L)   vdd_cpu_lit_s0, BUCK3    0x1C     2016 MHz   900.0 mV
 *
 *  - Rates and voltages: the last entries of cluster1_opp_table and
 *    cluster0_opp_table in mainline rk3576.dtsi (opp-microvolt
 *    <925000 925000 950000> and <900000 900000 950000>).  Never more.
 *  - Rails: dcdc-reg1 is vdd_cpu_big_s0 and dcdc-reg3 is vdd_cpu_lit_s0
 *    under pmic@23 on &i2c1, with regulator-min/max-microvolt 550000/950000,
 *    in all three boards' mainline device trees (rk3576-armsom-cm5.dtsi,
 *    rk3576-lckfb-tspi-3m.dts, rk3576-rock-4d.dts).
 *  - Registers: RK806_BUCK1_ON_VSEL 0x1A, RK806_BUCK3_ON_VSEL 0x1C,
 *    RK806_CHIP_NAME 0x5A, RK806_CHIP_VER 0x5B (include/linux/mfd/rk808.h).
 *    The selector is the whole byte, 500 mV + 6.25 mV per step up to 159
 *    (rk806_buck_voltage_ranges, vsel_mask 0xff, rk808-regulator.c), which
 *    is how mainline sets these rails (regulator_set_voltage_sel_regmap on
 *    the ON_VSEL register).  RK806_ID 0x8060 under RK8XX_ID_MSK 0xfff0 is
 *    the chip ID; the TaishanPi 3M's reads CHIP_NAME 0x80, VER 0x6A.
 *  - SoC variant: OTP byte 0x08 bits 4:0 (RK3576_OTP_SPECIFICATION_OFFSET in
 *    U-Boot's rk3576.c, specification-serial-number in the vendor DT), after
 *    the cpu-code at 0x02 reads 0x35 0x76.  The vendor kernel
 *    (rockchip_opp_select.c) gives 2016/2208 MHz only to the plain RK3576:
 *    RK3576S (0x13) stops at 1920/2112, RK3576J (0x0A) and RK3576M (0x0D)
 *    have their own lower tables, and mainline has no OPP for any of those
 *    rates.  So anything but a plain RK3576 stays at the default.
 *
 *  Order, and what is never written
 *  --------------------------------
 *  The cluster is already at the default rate (CpuPerf.c) when this runs.
 *  For each cluster: read the rail, raise it if it is below the target,
 *  read the selector back, wait out the ramp, and only then raise the
 *  clock.  Any failure leaves that cluster at the default rate, with its
 *  rail at or above what it was, which is the safe direction.  Nothing
 *  here lowers a voltage, so the "lower the clock before the voltage" half
 *  of the rule has no case to handle.  The only PMIC registers written are
 *  the two ON_VSEL selectors; the ramp configuration is not touched, so the
 *  wait assumes the slowest rate BUCKn_CONFIG[7:6] can select (6250 uV/us,
 *  rk806_ramp_delay_table_dcdc) plus a fixed margin.
 *
 *  The RK806 keeps its selectors across a SoC reset (seen on the TaishanPi
 *  3M for SLEEP_CONFIG0).  After a boot with Max, a warm restart into the
 *  default keeps the raised rails until the board is powered off; the log
 *  line "CpuMaxFreq: ... now" shows what they are on every boot.
 *
 *  PVTPLL
 *  ------
 *  TF-A runs both clusters from a PVTPLL (plat/rockchip/rk3576/scmi/
 *  rk3576_clk.c): a ring oscillator in the cluster's own supply whose
 *  output follows the voltage.  The SCMI rate only picks the ring length,
 *  and the A72 table uses the same length (5, 0) for 1608, 1800, 2016 and
 *  2112 MHz.  So the real frequency at a given setting is decided by the
 *  rail, and a rate read back over SCMI is TF-A's record of the request,
 *  not a measurement.
 *
 *  Copyright (c) 2026, Jiaxing Hu <gahing@gahingwoo.com>
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <Uefi.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/OtpLib.h>
#include <Library/PcdLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>
#include <Protocol/ArmScmiClock2Protocol.h>
#include <Protocol/I2cMaster.h>
#include <Protocol/RockchipI2cMasterProtocol.h>

#include <ScmiDefinitions.h>
#include <VarStoreData.h>

#include "RK3576DxeFormSetGuid.h"
#include "CpuMaxFreq.h"
#include "SettingStored.h"

//
// RK806 (include/linux/mfd/rk808.h, drivers/regulator/rk808-regulator.c)
//
#define RK806_CHIP_NAME                0x5A
#define RK806_CHIP_VER                 0x5B
#define RK806_ID                       0x8060
#define RK8XX_ID_MSK                   0xFFF0
#define RK806_BUCK1_ON_VSEL            0x1A
#define RK806_BUCK3_ON_VSEL            0x1C
#define RK806_BUCK_UV_BASE             500000
#define RK806_BUCK_UV_STEP             6250
#define RK806_BUCK_SEL_LINEAR_MAX      159
#define RK806_BUCK_SLOWEST_RAMP_UV_US  6250

//
// regulator-min/max-microvolt of vdd_cpu_big_s0 and vdd_cpu_lit_s0.  A rail
// that reads outside this is not what the device tree describes, and is
// left alone.
//
#define CPU_RAIL_UV_MIN  550000
#define CPU_RAIL_UV_MAX  950000

//
// Time added to the computed ramp before the clock goes up.  The RK806's
// own regulator-enable-ramp-delay is 400 us; this is more than twice that.
//
#define CPU_RAIL_SETTLE_US  1000

//
// OTP (U-Boot arch/arm/mach-rockchip/rk3576/rk3576.c)
//
#define RK3576_OTP_CPU_CODE_OFFSET       0x02
#define RK3576_OTP_SPECIFICATION_OFFSET  0x08

typedef struct {
  CONST CHAR8    *Cluster;
  CONST CHAR8    *Rail;
  UINT8          VselReg;
  UINT32         ScmiClock;
  UINT64         MaxHz;
  UINT32         MaxUv;
} CPU_CLUSTER_MAX;

STATIC CONST CPU_CLUSTER_MAX  mClusters[] = {
  { "A72 (ARMCLK_B)", "vdd_cpu_big_s0 (RK806 BUCK1)", RK806_BUCK1_ON_VSEL, SCMI_ARMCLK_B, 2208000000ULL, 925000 },
  { "A53 (ARMCLK_L)", "vdd_cpu_lit_s0 (RK806 BUCK3)", RK806_BUCK3_ON_VSEL, SCMI_ARMCLK_L, 2016000000ULL, 900000 },
};

//
// Both targets must be exact selector values inside the rail's range.
//
STATIC_ASSERT ((925000 - RK806_BUCK_UV_BASE) % RK806_BUCK_UV_STEP == 0, "BUCK1 target not on a selector step");
STATIC_ASSERT ((900000 - RK806_BUCK_UV_BASE) % RK806_BUCK_UV_STEP == 0, "BUCK3 target not on a selector step");
STATIC_ASSERT (925000 <= CPU_RAIL_UV_MAX, "BUCK1 target above the rail maximum");
STATIC_ASSERT (900000 <= CPU_RAIL_UV_MAX, "BUCK3 target above the rail maximum");

typedef struct {
  UINTN                OperationCount;
  EFI_I2C_OPERATION    Operation[2];
} RK806_I2C_REQUEST;

STATIC SCMI_CLOCK2_PROTOCOL   *mClock;
STATIC EFI_I2C_MASTER_PROTOCOL  *mI2c;
STATIC EFI_EVENT              mI2cNotifyEvent;
STATIC VOID                   *mI2cRegistration;

STATIC
EFI_STATUS
Rk806Read (
  IN  UINT8  Reg,
  OUT UINT8  *Value
  )
{
  RK806_I2C_REQUEST  Request;

  Request.OperationCount             = 2;
  Request.Operation[0].Flags         = 0;
  Request.Operation[0].LengthInBytes = 1;
  Request.Operation[0].Buffer        = &Reg;
  Request.Operation[1].Flags         = I2C_FLAG_READ;
  Request.Operation[1].LengthInBytes = 1;
  Request.Operation[1].Buffer        = Value;

  return mI2c->StartRequest (
                 mI2c,
                 FixedPcdGet8 (PcdRk806I2cAddress),
                 (EFI_I2C_REQUEST_PACKET *)&Request,
                 NULL,
                 NULL
                 );
}

STATIC
EFI_STATUS
Rk806Write (
  IN UINT8  Reg,
  IN UINT8  Value
  )
{
  RK806_I2C_REQUEST  Request;
  UINT8              Buffer[2];

  Buffer[0]                          = Reg;
  Buffer[1]                          = Value;
  Request.OperationCount             = 1;
  Request.Operation[0].Flags         = 0;
  Request.Operation[0].LengthInBytes = sizeof (Buffer);
  Request.Operation[0].Buffer        = Buffer;

  return mI2c->StartRequest (
                 mI2c,
                 FixedPcdGet8 (PcdRk806I2cAddress),
                 (EFI_I2C_REQUEST_PACKET *)&Request,
                 NULL,
                 NULL
                 );
}

STATIC
UINT32
VselToUv (
  IN UINT8  Vsel
  )
{
  return RK806_BUCK_UV_BASE + (UINT32)Vsel * RK806_BUCK_UV_STEP;
}

/**
  Read a CPU rail.  Fails for a selector outside the 6.25 mV range or a
  voltage outside the rail's device tree limits.
**/
STATIC
EFI_STATUS
ReadRail (
  IN  CONST CPU_CLUSTER_MAX  *Cluster,
  OUT UINT8                  *Vsel
  )
{
  EFI_STATUS  Status;

  Status = Rk806Read (Cluster->VselReg, Vsel);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: %a: read 0x%02x failed: %r\n", Cluster->Rail, Cluster->VselReg, Status));
    return Status;
  }

  if (*Vsel > RK806_BUCK_SEL_LINEAR_MAX) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: %a: selector 0x%02x is above 1.5 V, not a CPU rail\n", Cluster->Rail, *Vsel));
    return EFI_DEVICE_ERROR;
  }

  if ((VselToUv (*Vsel) < CPU_RAIL_UV_MIN) || (VselToUv (*Vsel) > CPU_RAIL_UV_MAX)) {
    DEBUG ((
      DEBUG_ERROR,
      "CpuMaxFreq: %a: %u uV is outside %u..%u uV\n",
      Cluster->Rail,
      VselToUv (*Vsel),
      CPU_RAIL_UV_MIN,
      CPU_RAIL_UV_MAX
      ));
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

/**
  Bring a rail up to the cluster's top OPP voltage.  Never lowers it and
  never goes above MaxUv.
**/
STATIC
EFI_STATUS
RaiseRail (
  IN CONST CPU_CLUSTER_MAX  *Cluster
  )
{
  EFI_STATUS  Status;
  UINT8       Before;
  UINT8       Target;
  UINT8       After;
  UINT32      DeltaUv;

  After = 0;
  Status = ReadRail (Cluster, &Before);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Target = (UINT8)((Cluster->MaxUv - RK806_BUCK_UV_BASE) / RK806_BUCK_UV_STEP);
  if (Before >= Target) {
    DEBUG ((
      DEBUG_ERROR,
      "CpuMaxFreq: %a: already %u uV, at or above %u uV, not written\n",
      Cluster->Rail,
      VselToUv (Before),
      Cluster->MaxUv
      ));
    return EFI_SUCCESS;
  }

  Status = Rk806Write (Cluster->VselReg, Target);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: %a: write 0x%02x failed: %r\n", Cluster->Rail, Target, Status));
    return Status;
  }

  Status = Rk806Read (Cluster->VselReg, &After);
  if (EFI_ERROR (Status) || (After != Target)) {
    DEBUG ((
      DEBUG_ERROR,
      "CpuMaxFreq: %a: wrote 0x%02x, read back 0x%02x (%r); putting 0x%02x back\n",
      Cluster->Rail,
      Target,
      After,
      Status,
      Before
      ));
    Rk806Write (Cluster->VselReg, Before);
    return EFI_DEVICE_ERROR;
  }

  DeltaUv = Cluster->MaxUv - VselToUv (Before);
  MicroSecondDelay (DeltaUv / RK806_BUCK_SLOWEST_RAMP_UV_US + 1 + CPU_RAIL_SETTLE_US);

  DEBUG ((
    DEBUG_ERROR,
    "CpuMaxFreq: %a: %u uV -> %u uV (selector 0x%02x -> 0x%02x)\n",
    Cluster->Rail,
    VselToUv (Before),
    Cluster->MaxUv,
    Before,
    Target
    ));
  return EFI_SUCCESS;
}

STATIC
VOID
RaiseClock (
  IN CONST CPU_CLUSTER_MAX  *Cluster
  )
{
  EFI_STATUS  Status;
  UINT64      Rate;

  Status = mClock->RateSet (mClock, Cluster->ScmiClock, Cluster->MaxHz);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: %a: RateSet %lu Hz failed: %r\n", Cluster->Cluster, Cluster->MaxHz, Status));
    return;
  }

  Rate   = 0;
  Status = mClock->RateGet (mClock, Cluster->ScmiClock, &Rate);
  DEBUG ((DEBUG_ERROR, "CpuMaxFreq: %a: now %lu Hz (%r)\n", Cluster->Cluster, Rate, Status));
}

/**
  TRUE for a plain RK3576, the only variant the top OPPs are for.
**/
STATIC
BOOLEAN
IsPlainRk3576 (
  VOID
  )
{
  UINT8  CpuCode[2];
  UINT8  Specification;

  ZeroMem (CpuCode, sizeof (CpuCode));
  Specification = 0xFF;
  OtpRead (RK3576_OTP_CPU_CODE_OFFSET, sizeof (CpuCode), CpuCode);
  OtpRead (RK3576_OTP_SPECIFICATION_OFFSET, sizeof (Specification), &Specification);

  DEBUG ((
    DEBUG_ERROR,
    "CpuMaxFreq: OTP cpu-code %02x %02x, specification 0x%02x\n",
    CpuCode[0],
    CpuCode[1],
    Specification & 0x1F
    ));

  //
  // A read that did not work comes back zeroed, and a zero specification
  // is also what a plain chip has, so the cpu-code has to prove the read.
  //
  if ((CpuCode[0] != 0x35) || (CpuCode[1] != 0x76)) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: OTP does not read as an RK3576, cannot tell the variant\n"));
    return FALSE;
  }

  //
  // U-Boot prints the variant as '@' + specification when it is above 1
  // (J = 0x0A, M = 0x0D, S = 0x13); 0 and 1 are the plain RK3576.
  //
  if ((Specification & 0x1F) > 1) {
    DEBUG ((
      DEBUG_ERROR,
      "CpuMaxFreq: this is an RK3576%c, whose top OPPs are below 2016/2208 MHz and not in mainline\n",
      '@' + (Specification & 0x1F)
      ));
    return FALSE;
  }

  return TRUE;
}

STATIC
BOOLEAN
IsRk806 (
  VOID
  )
{
  UINT8  Name;
  UINT8  Ver;

  if (EFI_ERROR (Rk806Read (RK806_CHIP_NAME, &Name)) ||
      EFI_ERROR (Rk806Read (RK806_CHIP_VER, &Ver)))
  {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: no answer from the PMIC at 0x%02x\n", FixedPcdGet8 (PcdRk806I2cAddress)));
    return FALSE;
  }

  if ((((UINT32)Name << 8 | Ver) & RK8XX_ID_MSK) != RK806_ID) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: PMIC ID 0x%02x%02x is not an RK806\n", Name, Ver));
    return FALSE;
  }

  return TRUE;
}

STATIC
VOID
CpuMaxFreqRun (
  VOID
  )
{
  UINT8  Setting;
  UINT8  Vsel;
  UINTN  Index;

  Setting = PcdGet8 (PcdCpuMaxFreq);

  if (!IsRk806 ()) {
    return;
  }

  //
  // Say what the rails are on every boot, whatever the setting: nothing
  // else in the firmware knows which voltage the default rate runs at.
  //
  for (Index = 0; Index < ARRAY_SIZE (mClusters); Index++) {
    if (!EFI_ERROR (ReadRail (&mClusters[Index], &Vsel))) {
      DEBUG ((DEBUG_ERROR, "CpuMaxFreq: %a: %u uV (selector 0x%02x)\n", mClusters[Index].Rail, VselToUv (Vsel), Vsel));
    }
  }

  if (Setting != CPU_MAX_FREQ_MAX) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: setting is the default rate, nothing changed\n"));
    return;
  }

  if (!IsPlainRk3576 ()) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: staying at the default rate\n"));
    return;
  }

  for (Index = 0; Index < ARRAY_SIZE (mClusters); Index++) {
    if (EFI_ERROR (RaiseRail (&mClusters[Index]))) {
      DEBUG ((DEBUG_ERROR, "CpuMaxFreq: %a stays at the default rate\n", mClusters[Index].Cluster));
      continue;
    }

    RaiseClock (&mClusters[Index]);
  }
}

STATIC
EFI_I2C_MASTER_PROTOCOL *
FindPmicBus (
  VOID
  )
{
  EFI_STATUS                    Status;
  EFI_HANDLE                    *Handles;
  UINTN                         Count;
  UINTN                         Index;
  ROCKCHIP_I2C_MASTER_PROTOCOL  *Rockchip;
  EFI_I2C_MASTER_PROTOCOL       *Master;

  Master = NULL;
  Status = gBS->LocateHandleBuffer (ByProtocol, &gRockchipI2cMasterProtocolGuid, NULL, &Count, &Handles);
  if (EFI_ERROR (Status)) {
    return NULL;
  }

  for (Index = 0; Index < Count; Index++) {
    Status = gBS->HandleProtocol (Handles[Index], &gRockchipI2cMasterProtocolGuid, (VOID **)&Rockchip);
    if (EFI_ERROR (Status) || (Rockchip->Bus != FixedPcdGet8 (PcdRk806I2cBus))) {
      continue;
    }

    Status = gBS->HandleProtocol (Handles[Index], &gEfiI2cMasterProtocolGuid, (VOID **)&Master);
    if (EFI_ERROR (Status)) {
      Master = NULL;
    }

    break;
  }

  FreePool (Handles);
  return Master;
}

STATIC
VOID
EFIAPI
OnI2cMasterAvailable (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  mI2c = FindPmicBus ();
  if (mI2c == NULL) {
    return;   // another bus; wait for the PMIC's
  }

  gBS->CloseEvent (Event);
  mI2cNotifyEvent = NULL;

  CpuMaxFreqRun ();
}

VOID
RK3576CpuMaxFreqSetupVariables (
  VOID
  )
{
  EFI_STATUS  Status;
  UINTN       Size;
  UINT8       Var8;

  Var8   = FixedPcdGetBool (PcdCpuMaxFreqSupported) ? 1 : 0;
  Status = gRT->SetVariable (
                  L"CpuMaxFreqSupported",
                  &gRK3576DxeFormSetGuid,
                  EFI_VARIABLE_BOOTSERVICE_ACCESS,
                  sizeof (Var8),
                  &Var8
                  );
  SETTING_STORED (Status);

  Size   = sizeof (UINT8);
  Status = gRT->GetVariable (L"CpuMaxFreq", &gRK3576DxeFormSetGuid, NULL, &Size, &Var8);
  if (EFI_ERROR (Status) || (Var8 > CPU_MAX_FREQ_MAX)) {
    Status = PcdSet8S (PcdCpuMaxFreq, FixedPcdGet8 (PcdCpuMaxFreqDefault));
    SETTING_STORED (Status);
  }
}

//
// For the Windows CPU governor (vitacpufreq, Platform/Anbernic/VitaPro
// CpuFreq.asl): whether this chip may run mainline's top operating points
// (A53 2016 MHz, A72 2208 MHz). Volatile, BS|RT, one byte. The driver reads
// it with ExGetFirmwareEnvironmentVariable and stays at 1800 MHz unless it
// reads 1.
//
// Always 0: the RG Vita Pro stays at 1800 MHz at most, the rate this
// firmware boots both clusters at (VitaPro.dsc), so no rate above 1800 MHz
// is ever offered to Windows, whatever the chip's OTP says.
// vitacpufreq 1.0.0.2 and later carry no operating point above 1800 MHz
// either.
//
STATIC EFI_GUID  mVitaCpuDvfsGuid = {
  0x7d3c1a52, 0x6b0e, 0x4c71, { 0x9e, 0x2a, 0x5f, 0x81, 0x3d, 0x40, 0xc6, 0x19 }
};

STATIC
VOID
PublishCpuTopOpp (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT8       Top;

  Top    = 0;
  Status = gRT->SetVariable (
                  L"VitaCpuTopOpp",
                  &mVitaCpuDvfsGuid,
                  EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  sizeof (Top),
                  &Top
                  );
  DEBUG ((DEBUG_ERROR, "CpuMaxFreq: VitaCpuTopOpp = %u (%r)\n", Top, Status));
}

VOID
RK3576CpuMaxFreqStart (
  IN SCMI_CLOCK2_PROTOCOL  *Clock
  )
{
  PublishCpuTopOpp ();

  if (!FixedPcdGetBool (PcdCpuMaxFreqSupported)) {
    return;
  }

  //
  // The PMIC's bus is set up by I2cDxe, which may not have run yet.  The
  // notify fires at once for buses already there.
  //
  mClock          = Clock;
  mI2cNotifyEvent = EfiCreateProtocolNotifyEvent (
                      &gRockchipI2cMasterProtocolGuid,
                      TPL_CALLBACK,
                      OnI2cMasterAvailable,
                      NULL,
                      &mI2cRegistration
                      );
  if (mI2cNotifyEvent == NULL) {
    DEBUG ((DEBUG_ERROR, "CpuMaxFreq: could not register for the I2C bus, staying at the default rate\n"));
  }
}

//
// CPU rail log and rail-first test builds (PcdCpuRailLog, PcdCpuRailMinUv)
// ------------------------------------------------------------------------
//
// For the Windows 0x1A/0x5100 investigation on the RG Vita Pro: the board
// runs its clusters at 1800 MHz (VitaPro.dsc), and nothing in the firmware
// sets the CPU rails, so whatever the PMIC or the SPL left on BUCK1 and
// BUCK3 is what the cores get.  Mainline wants 825 mV (A53) and 800 mV
// (A72) at 1800 MHz.  These builds:
//
//   - always (PcdCpuRailLog): read both rails' ON_VSEL and the PMIC ID,
//     and write one record per boot to the NV variable VitaCpuRailLog;
//   - with PcdCpuRailMinUv: raise each rail below that value to it, read
//     the selector back and wait out the ramp exactly as RaiseRail() does,
//     and only then set that cluster to PcdCPU{L,B}ClusterClockHz.  A rail
//     that cannot be read or raised leaves its cluster at the boot rate.
//
// The record goes to the FIT nvdata store on the card: a variable written
// before ReadyToBoot is in RkFvbDxe's buffer when it dumps the store to the
// boot medium (ReadyToBoot, every image load after it, and reset).  The
// store is append-only until reclaimed, so earlier boots' records stay as
// deleted entries; read-rail-log.py prints all of them from a saved
// firmware-region image.
//

#define VITA_RAIL_LOG_SIGNATURE  SIGNATURE_32 ('V', 'R', 'L', '1')

//
// {06c3e6c8-1496-4948-a61b-371b9e0488be}
//
STATIC EFI_GUID  mVitaRailLogGuid = {
  0x06c3e6c8, 0x1496, 0x4948, { 0xa6, 0x1b, 0x37, 0x1b, 0x9e, 0x04, 0x88, 0xbe }
};

#define VITA_RAIL_FLAG_PMIC_OK         BIT0   // RK806 ID read and matched
#define VITA_RAIL_FLAG_RAISE_WANTED    BIT1   // PcdCpuRailMinUv != 0
#define VITA_RAIL_FLAG_BUCK1_OK        BIT2   // BUCK1 at or raised to the minimum
#define VITA_RAIL_FLAG_BUCK3_OK        BIT3   // BUCK3 at or raised to the minimum
#define VITA_RAIL_FLAG_CLOCKS_HERE     BIT4   // this code set the clocks (rail-first)
#define VITA_RAIL_FLAG_RATE_B_FAILED   BIT5   // ARMCLK_B RateSet failed or skipped
#define VITA_RAIL_FLAG_RATE_L_FAILED   BIT6   // ARMCLK_L RateSet failed or skipped

#pragma pack (1)
typedef struct {
  UINT32    Signature;      // 'VRL1'
  UINT16    Version;        // 1
  UINT16    Size;           // sizeof (VITA_RAIL_LOG)
  UINT32    Sequence;       // previous record's + 1
  UINT8     BuildTag;       // PcdCpuRailBuildTag: 1 CPU1608, 2 CPU1800-Rails
  UINT8     Flags;          // VITA_RAIL_FLAG_*
  UINT8     PmicName;       // RK806 CHIP_NAME (0x5A)
  UINT8     PmicVer;        // RK806 CHIP_VER (0x5B)
  UINT8     Buck1Before;    // BUCK1_ON_VSEL (0x1A) at boot, 0xFF unread
  UINT8     Buck3Before;    // BUCK3_ON_VSEL (0x1C) at boot, 0xFF unread
  UINT8     Buck1After;     // after any raise, read back; 0xFF unread
  UINT8     Buck3After;
  UINT32    MinUv;          // PcdCpuRailMinUv
  UINT64    BootHzB;        // ARMCLK_B before anything changed it (0 unknown)
  UINT64    BootHzL;        // ARMCLK_L
  UINT64    RequestedHzB;   // PcdCPUBClusterClockHz
  UINT64    RequestedHzL;   // PcdCPULClusterClockHz
  UINT64    ReadbackHzB;    // SCMI RateGet after the clocks were set
  UINT64    ReadbackHzL;
} VITA_RAIL_LOG;
#pragma pack ()

STATIC SCMI_CLOCK2_PROTOCOL  *mRailClock;
STATIC EFI_EVENT             mRailNotifyEvent;
STATIC VOID                  *mRailRegistration;
STATIC VITA_RAIL_LOG         mRailLog;

/**
  Raise a rail to at least TargetUv: read, write, read back, wait the ramp.
  Never lowers it.  Returns the selector now on the rail in *After.
**/
STATIC
EFI_STATUS
RailRaiseTo (
  IN  CONST CPU_CLUSTER_MAX  *Cluster,
  IN  UINT8                  Before,
  IN  UINT32                 TargetUv,
  OUT UINT8                  *After
  )
{
  EFI_STATUS  Status;
  UINT8       Target;

  *After = Before;
  if ((TargetUv < CPU_RAIL_UV_MIN) || (TargetUv > CPU_RAIL_UV_MAX) ||
      (((TargetUv - RK806_BUCK_UV_BASE) % RK806_BUCK_UV_STEP) != 0))
  {
    DEBUG ((DEBUG_ERROR, "CpuRail: %a: target %u uV is not a valid CPU rail selector\n", Cluster->Rail, TargetUv));
    return EFI_INVALID_PARAMETER;
  }

  Target = (UINT8)((TargetUv - RK806_BUCK_UV_BASE) / RK806_BUCK_UV_STEP);
  if (Before >= Target) {
    DEBUG ((DEBUG_ERROR, "CpuRail: %a: %u uV, at or above %u uV, not written\n", Cluster->Rail, VselToUv (Before), TargetUv));
    return EFI_SUCCESS;
  }

  Status = Rk806Write (Cluster->VselReg, Target);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "CpuRail: %a: write 0x%02x failed: %r\n", Cluster->Rail, Target, Status));
    return Status;
  }

  Status = Rk806Read (Cluster->VselReg, After);
  if (EFI_ERROR (Status) || (*After != Target)) {
    DEBUG ((
      DEBUG_ERROR,
      "CpuRail: %a: wrote 0x%02x, read back 0x%02x (%r); putting 0x%02x back\n",
      Cluster->Rail,
      Target,
      *After,
      Status,
      Before
      ));
    Rk806Write (Cluster->VselReg, Before);
    if (EFI_ERROR (Rk806Read (Cluster->VselReg, After))) {
      *After = 0xFF;
    }

    return EFI_DEVICE_ERROR;
  }

  MicroSecondDelay ((TargetUv - VselToUv (Before)) / RK806_BUCK_SLOWEST_RAMP_UV_US + 1 + CPU_RAIL_SETTLE_US);
  DEBUG ((
    DEBUG_ERROR,
    "CpuRail: %a: %u uV -> %u uV (selector 0x%02x -> 0x%02x)\n",
    Cluster->Rail,
    VselToUv (Before),
    TargetUv,
    Before,
    Target
    ));
  return EFI_SUCCESS;
}

STATIC
BOOLEAN
RailSetClock (
  IN  UINT32       ScmiClock,
  IN  CONST CHAR8  *Name,
  IN  UINT64       TargetHz
  )
{
  EFI_STATUS  Status;

  if (TargetHz == 0) {
    return FALSE;
  }

  Status = mRailClock->RateSet (mRailClock, ScmiClock, TargetHz);
  DEBUG ((DEBUG_ERROR, "CpuRail: %a: RateSet %lu Hz: %r\n", Name, TargetHz, Status));
  return !EFI_ERROR (Status);
}

STATIC
VOID
RailWriteLog (
  VOID
  )
{
  EFI_STATUS     Status;
  VITA_RAIL_LOG  Previous;
  UINTN          Size;
  UINT64         Rate;

  Rate   = 0;
  Status = mRailClock->RateGet (mRailClock, SCMI_ARMCLK_B, &Rate);
  mRailLog.ReadbackHzB = EFI_ERROR (Status) ? 0 : Rate;
  Rate   = 0;
  Status = mRailClock->RateGet (mRailClock, SCMI_ARMCLK_L, &Rate);
  mRailLog.ReadbackHzL = EFI_ERROR (Status) ? 0 : Rate;

  Size = sizeof (Previous);
  ZeroMem (&Previous, sizeof (Previous));
  Status = gRT->GetVariable (L"VitaCpuRailLog", &mVitaRailLogGuid, NULL, &Size, &Previous);
  mRailLog.Sequence = (!EFI_ERROR (Status) && (Previous.Signature == VITA_RAIL_LOG_SIGNATURE))
                      ? Previous.Sequence + 1 : 1;

  Status = gRT->SetVariable (
                  L"VitaCpuRailLog",
                  &mVitaRailLogGuid,
                  EFI_VARIABLE_NON_VOLATILE | EFI_VARIABLE_BOOTSERVICE_ACCESS | EFI_VARIABLE_RUNTIME_ACCESS,
                  sizeof (mRailLog),
                  &mRailLog
                  );
  DEBUG ((
    DEBUG_ERROR,
    "CpuRail: log #%u (%r): tag %u flags 0x%02x BUCK1 0x%02x->0x%02x BUCK3 0x%02x->0x%02x, B %lu->%lu Hz, L %lu->%lu Hz\n",
    mRailLog.Sequence,
    Status,
    mRailLog.BuildTag,
    mRailLog.Flags,
    mRailLog.Buck1Before,
    mRailLog.Buck1After,
    mRailLog.Buck3Before,
    mRailLog.Buck3After,
    mRailLog.BootHzB,
    mRailLog.ReadbackHzB,
    mRailLog.BootHzL,
    mRailLog.ReadbackHzL
    ));
}

STATIC
VOID
RailRun (
  VOID
  )
{
  UINT8    Vsel;
  UINT8    After;
  UINT32   MinUv;
  BOOLEAN  Ok[ARRAY_SIZE (mClusters)];
  UINTN    Index;

  MinUv = FixedPcdGet32 (PcdCpuRailMinUv);
  if (MinUv != 0) {
    mRailLog.Flags |= VITA_RAIL_FLAG_RAISE_WANTED | VITA_RAIL_FLAG_CLOCKS_HERE;
  }

  if (EFI_ERROR (Rk806Read (RK806_CHIP_NAME, &mRailLog.PmicName)) ||
      EFI_ERROR (Rk806Read (RK806_CHIP_VER, &mRailLog.PmicVer)) ||
      (((((UINT32)mRailLog.PmicName << 8) | mRailLog.PmicVer) & RK8XX_ID_MSK) != RK806_ID))
  {
    DEBUG ((DEBUG_ERROR, "CpuRail: no RK806 at 0x%02x; rails not read\n", FixedPcdGet8 (PcdRk806I2cAddress)));
    if (MinUv != 0) {
      mRailLog.Flags |= VITA_RAIL_FLAG_RATE_B_FAILED | VITA_RAIL_FLAG_RATE_L_FAILED;
      DEBUG ((DEBUG_ERROR, "CpuRail: rails unknown, both clusters stay at the boot rate\n"));
    }

    RailWriteLog ();
    return;
  }

  mRailLog.Flags |= VITA_RAIL_FLAG_PMIC_OK;

  //
  // mClusters[0] is the A72 on BUCK1, mClusters[1] the A53 on BUCK3.
  //
  for (Index = 0; Index < ARRAY_SIZE (mClusters); Index++) {
    Ok[Index] = FALSE;
    After     = 0xFF;
    Vsel      = 0xFF;   // stays 0xFF if the I2C read fails; an out-of-range raw value is kept
    if (EFI_ERROR (ReadRail (&mClusters[Index], &Vsel))) {
      After = Vsel;
    } else {
      DEBUG ((DEBUG_ERROR, "CpuRail: %a: %u uV at boot (selector 0x%02x)\n", mClusters[Index].Rail, VselToUv (Vsel), Vsel));
      After = Vsel;
      if (MinUv == 0) {
        Ok[Index] = TRUE;
      } else {
        Ok[Index] = !EFI_ERROR (RailRaiseTo (&mClusters[Index], Vsel, MinUv, &After));
      }
    }

    if (Index == 0) {
      mRailLog.Buck1Before = Vsel;
      mRailLog.Buck1After  = After;
      mRailLog.Flags      |= Ok[Index] ? VITA_RAIL_FLAG_BUCK1_OK : 0;
    } else {
      mRailLog.Buck3Before = Vsel;
      mRailLog.Buck3After  = After;
      mRailLog.Flags      |= Ok[Index] ? VITA_RAIL_FLAG_BUCK3_OK : 0;
    }
  }

  if (MinUv != 0) {
    //
    // Rail first, then that cluster's clock; a cluster whose rail is not at
    // the minimum stays at the boot rate.
    //
    if (!Ok[0] || !RailSetClock (SCMI_ARMCLK_B, "ARMCLK_B (A72)", mRailLog.RequestedHzB)) {
      mRailLog.Flags |= VITA_RAIL_FLAG_RATE_B_FAILED;
    }

    if (!Ok[1] || !RailSetClock (SCMI_ARMCLK_L, "ARMCLK_L (A53)", mRailLog.RequestedHzL)) {
      mRailLog.Flags |= VITA_RAIL_FLAG_RATE_L_FAILED;
    }
  }

  RailWriteLog ();
}

STATIC
VOID
EFIAPI
OnI2cMasterAvailableForRail (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  mI2c = FindPmicBus ();
  if (mI2c == NULL) {
    return;   // another bus; wait for the PMIC's
  }

  gBS->CloseEvent (Event);
  mRailNotifyEvent = NULL;

  RailRun ();
}

VOID
RK3576CpuRailStart (
  IN SCMI_CLOCK2_PROTOCOL  *Clock,
  IN UINT64                BootHzL,
  IN UINT64                BootHzB
  )
{
  if (!FixedPcdGetBool (PcdCpuRailLog) && (FixedPcdGet32 (PcdCpuRailMinUv) == 0)) {
    return;
  }

  ZeroMem (&mRailLog, sizeof (mRailLog));
  mRailLog.Signature    = VITA_RAIL_LOG_SIGNATURE;
  mRailLog.Version      = 1;
  mRailLog.Size         = sizeof (mRailLog);
  mRailLog.BuildTag     = FixedPcdGet8 (PcdCpuRailBuildTag);
  mRailLog.MinUv        = FixedPcdGet32 (PcdCpuRailMinUv);
  mRailLog.Buck1Before  = 0xFF;
  mRailLog.Buck3Before  = 0xFF;
  mRailLog.Buck1After   = 0xFF;
  mRailLog.Buck3After   = 0xFF;
  mRailLog.BootHzB      = BootHzB;
  mRailLog.BootHzL      = BootHzL;
  mRailLog.RequestedHzB = PcdGet64 (PcdCPUBClusterClockHz);
  mRailLog.RequestedHzL = PcdGet64 (PcdCPULClusterClockHz);
  mRailClock            = Clock;

  mRailNotifyEvent = EfiCreateProtocolNotifyEvent (
                       &gRockchipI2cMasterProtocolGuid,
                       TPL_CALLBACK,
                       OnI2cMasterAvailableForRail,
                       NULL,
                       &mRailRegistration
                       );
  if (mRailNotifyEvent == NULL) {
    DEBUG ((DEBUG_ERROR, "CpuRail: could not register for the I2C bus; no rail log, clocks %a\n",
            (FixedPcdGet32 (PcdCpuRailMinUv) != 0) ? "stay at the boot rate" : "as set"));
  }
}
