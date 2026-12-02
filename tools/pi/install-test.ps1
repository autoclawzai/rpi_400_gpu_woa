<#
  install-test.ps1 - ONE command: download CI package, arm the guard, install, wait, print result.
  Never touches network adapters. Never reboots. If the Pi crashes/reboots while armed,
  PCMCP-GpuGuard removes the test driver on next startup.
  Usage: install-test.ps1 [-TestId phase1a]
#>
param([string]$TestId = 'phase1a', [string]$Repo = 'autoclawzai/rpi_400_gpu_woa')
$ErrorActionPreference = 'Stop'
$root = 'C:\ProgramData\pcmcp\gpu'
$guard = "$root\gpu-guard.ps1"
$pk = "$root\pkg"
if (-not (Test-Path $guard)) { throw 'guard missing: copy gpu-guard.ps1 and run -Register first' }

# 0. gate: test signing must be on
$ts = (bcdedit /enum '{current}' | Out-String)
if ($ts -notmatch 'testsigning\s+Yes') { Write-Output 'WARN: testsigning not Yes (bcdedit). Install may fail with code 52.' }

# 1. fetch package (public release)
Remove-Item $pk -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $pk | Out-Null
[Net.ServicePointManager]::SecurityProtocol = 'Tls12'
Invoke-WebRequest "https://github.com/$Repo/releases/download/gpu-latest/pkg.zip" -OutFile "$root\pkg.zip" -UseBasicParsing
Expand-Archive "$root\pkg.zip" $pk -Force

# 2. trust test cert
Import-Certificate -FilePath "$pk\test.cer" -CertStoreLocation Cert:\LocalMachine\Root | Out-Null
Import-Certificate -FilePath "$pk\test.cer" -CertStoreLocation Cert:\LocalMachine\TrustedPublisher | Out-Null

# 3. install + arm guard
$inf = Get-ChildItem $pk -Filter *.inf | Select -First 1
$o = & pnputil.exe /add-driver $inf.FullName /install 2>&1 | Out-String
Write-Output $o
if ($o -match '(oem\d+\.inf)') { & powershell -NoProfile -File $guard -Arm $Matches[1] -TestId $TestId }
Start-Sleep 5

# 4. report
$d = Get-PnpDevice -InstanceId 'ACPI\BCM2850\0'
"status=$($d.Status) problem=$($d.Problem)"
$k = 'HKLM:\SYSTEM\CurrentControlSet\Enum\ACPI\BCM2850\0\Device Parameters'
"ResLog: " + (Get-ItemProperty $k -ErrorAction SilentlyContinue).ResLog
"Ethernet: " + (Get-NetAdapter -Name Ethernet).Status
