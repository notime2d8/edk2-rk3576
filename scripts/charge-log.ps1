# SPDX-License-Identifier: BSD-2-Clause-Patent
<#
.SYNOPSIS
  Reads what the RG Vita Pro's charge screen measured, and chooses what it
  switches off. Run in Windows on the Vita, as administrator.
.EXAMPLE
  charge-log.ps1 > log.txt     the log as hex text, for scripts/charge-log.py
.EXAMPLE
  charge-log.ps1 -Save 0x9F    all savings, 8 minutes on and 8 minutes off, to compare
.EXAMPLE
  charge-log.ps1 -Save 0       nothing is switched off (one bit per part: ChargePower.h)
.EXAMPLE
  charge-log.ps1 -Save -1      back to the standard: everything
#>
param([int]$Save = -2, [string]$Name = 'ChargeScreenLog')
$ErrorActionPreference = 'Stop'
$guid = '{7d3a1c52-4be9-4f0e-9a61-2c8e55d013a7}'
Add-Type -Namespace Vita -Name Nvram -MemberDefinition @'
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern uint GetFirmwareEnvironmentVariableW(string name, string guid, byte[] data, uint size);
[DllImport("kernel32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
public static extern bool SetFirmwareEnvironmentVariableExW(string name, string guid, byte[] data, uint size, uint attributes);
[DllImport("advapi32.dll", SetLastError = true)]
static extern bool OpenProcessToken(IntPtr process, uint access, out IntPtr token);
[DllImport("advapi32.dll", CharSet = CharSet.Unicode, SetLastError = true)]
static extern bool LookupPrivilegeValueW(string system, string name, out long luid);
[StructLayout(LayoutKind.Sequential, Pack = 4)]
struct Privilege { public uint Count; public long Luid; public uint Attributes; }
[DllImport("advapi32.dll", SetLastError = true)]
static extern bool AdjustTokenPrivileges(IntPtr token, bool disable, ref Privilege state, uint size, IntPtr old, IntPtr oldSize);
public static bool Enable() {
    IntPtr token;
    Privilege p = new Privilege { Count = 1, Attributes = 2 };
    return OpenProcessToken(new IntPtr(-1), 0x28, out token)
        && LookupPrivilegeValueW(null, "SeSystemEnvironmentPrivilege", out p.Luid)
        && AdjustTokenPrivileges(token, false, ref p, 0, IntPtr.Zero, IntPtr.Zero)
        && Marshal.GetLastWin32Error() == 0;
}
'@
if (-not [Vita.Nvram]::Enable()) { throw 'run this as administrator' }

if ($Save -ne -2) {
    if ($Save -lt -1 -or $Save -gt 255) { throw 'Save is -1 or 0 to 255' }
    [byte[]]$value = @()
    if ($Save -ge 0) { $value = [byte[]]@($Save) }
    if (-not [Vita.Nvram]::SetFirmwareEnvironmentVariableExW('ChargeScreenSave', $guid, $value, $value.Length, 7)) {
        $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
        # 203: there was none to delete.
        if ($Save -ne -1 -or $code -ne 203) { throw "the setting was not stored: error $code" }
    }
    'stored; it counts from the next charge with the Vita off'
    return
}

$data = New-Object byte[] 8192
$size = [Vita.Nvram]::GetFirmwareEnvironmentVariableW($Name, $guid, $data, $data.Length)
if ($size -eq 0) {
    $code = [Runtime.InteropServices.Marshal]::GetLastWin32Error()
    if ($code -eq 203) { throw 'no log yet: charge with the Vita off for more than a minute' }
    throw "the log cannot be read: error $code"
}
for ($at = 0; $at -lt $size; $at += 16) {
    [BitConverter]::ToString($data, $at, [Math]::Min(16, $size - $at)).Replace('-', ' ')
}
