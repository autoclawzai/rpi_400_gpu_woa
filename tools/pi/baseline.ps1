<#
  baseline.ps1 - READ-ONLY snapshot of Pi GPU-related state. Safe: changes nothing.
  Output: C:\ProgramData\pcmcp\gpu\baseline.txt  (+ acpi\*.bin dumps, base64 in acpi\*.b64)
#>
$ErrorActionPreference = 'SilentlyContinue'
$root = 'C:\ProgramData\pcmcp\gpu'
New-Item -ItemType Directory -Force -Path "$root\acpi" | Out-Null
$out = "$root\baseline.txt"

$sb = New-Object System.Text.StringBuilder
function Add($t) { [void]$sb.AppendLine($t) }

Add "== host =="
Add "$env:COMPUTERNAME $env:PROCESSOR_ARCHITECTURE"
Add ((Get-CimInstance Win32_OperatingSystem | % { "$($_.Caption) $($_.Version)" }))
Add ((Get-CimInstance Win32_BIOS | % { "$($_.Manufacturer) $($_.SMBIOSBIOSVersion)" }))
Add "== ethernet (must be Up) =="
Add ((Get-NetAdapter -Name 'Ethernet' | % { "$($_.Name) $($_.Status) $($_.LinkSpeed)" }))
Add "== bcdedit current =="
Add ((bcdedit /enum '{current}' | Out-String))
Add "== GPU / VCIQ ACPI devices =="
foreach ($id in 'ACPI\BCM2850\0','ACPI\BCM2835\0','ACPI\BCM2849\0') {
  $d = Get-PnpDevice -InstanceId $id
  if ($d) { Add "$id status=$($d.Status) problem=$($d.Problem)" }
}
Add "== BootConfig resources (raw hex) =="
foreach ($k in 'BCM2850','BCM2849') {
  $p = "HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\$k\0\LogConf"
  $v = (Get-ItemProperty $p).BootConfig
  if ($v) { Add ("$k BootConfig: " + (($v | % { $_.ToString('x2') }) -join '')) }
}

# ACPI tables via GetSystemFirmwareTable
Add-Type -TypeDefinition @"
using System; using System.Runtime.InteropServices;
public static class Fw {
  [DllImport("kernel32.dll")] public static extern uint EnumSystemFirmwareTables(uint sig, byte[] buf, uint size);
  [DllImport("kernel32.dll")] public static extern uint GetSystemFirmwareTable(uint sig, uint id, byte[] buf, uint size);
}
"@
$ACPI = 0x41435049
$n = [Fw]::EnumSystemFirmwareTables($ACPI, $null, 0)
$list = New-Object byte[] $n
[void][Fw]::EnumSystemFirmwareTables($ACPI, $list, $n)
for ($i = 0; $i -lt $n; $i += 4) {
  $name = [Text.Encoding]::ASCII.GetString($list, $i, 4)
  $id = [BitConverter]::ToUInt32($list, $i)
  $sz = [Fw]::GetSystemFirmwareTable($ACPI, $id, $null, 0)
  $buf = New-Object byte[] $sz
  [void][Fw]::GetSystemFirmwareTable($ACPI, $id, $buf, $sz)
  [IO.File]::WriteAllBytes("$root\acpi\$name.bin", $buf)
  [IO.File]::WriteAllText("$root\acpi\$name.b64", [Convert]::ToBase64String($buf))
  Add "ACPI table $name size=$sz"
}
[IO.File]::WriteAllText($out, $sb.ToString())
"done: $out"
