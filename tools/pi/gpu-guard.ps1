<#
  gpu-guard.ps1 - safety net for GPU driver tests on the Pi 400 (Win11 ARM64).
  Runs as SYSTEM via scheduled task "PCMCP-GpuGuard" at every startup.

  State machine (clock-free, the Pi has no RTC):
    state.json = { state: idle|testing|ok, bootcount_at_install, published_name, test_id }
    - every startup: bootcount++
    - state=testing and bootcount > bootcount_at_install  => a reboot/crash happened while a
      test driver was installed => REVERT (delete driver package, leave BCM2850 driverless)
    - tools: -Register (create task), -Arm (called by installer), -Confirm (tests passed), -Revert
  RULE: this script never touches network adapters (Ethernet must stay up).
#>
param(
  [switch]$Register, [switch]$Startup, [switch]$Revert, [switch]$Confirm, [switch]$Status,
  [string]$Arm, [string]$TestId = 'manual'
)
$ErrorActionPreference = 'Stop'
$root  = 'C:\ProgramData\pcmcp\gpu'
$state = Join-Path $root 'state.json'
$log   = Join-Path $root 'guard.log'
New-Item -ItemType Directory -Force -Path $root | Out-Null

function Log($m) { Add-Content -Path $log -Value ("[{0}] {1}" -f (Get-Date -Format 's'), $m) }
function Load-State {
  if (Test-Path $state) { return Get-Content $state -Raw | ConvertFrom-Json }
  return [pscustomobject]@{ state='idle'; bootcount=0; bootcount_at_install=0; published_name=''; test_id='' }
}
function Save-State($s) { $s | ConvertTo-Json | Set-Content -Path $state -Encoding UTF8 }

function Do-Revert($s, $why) {
  Log "REVERT ($why) published=$($s.published_name)"
  if ($s.published_name) {
    & pnputil.exe /delete-driver $s.published_name /uninstall /force 2>&1 | ForEach-Object { Log "pnputil: $_" }
  }
  $s.state = 'idle'; $s.published_name = ''
  Save-State $s
}

if ($Register) {
  $self = $MyInvocation.MyCommand.Path
  $dst  = Join-Path $root 'gpu-guard.ps1'
  if ($self -ne $dst) { Copy-Item $self $dst -Force }
  $act = New-ScheduledTaskAction -Execute 'powershell.exe' -Argument "-NoProfile -ExecutionPolicy Bypass -File `"$dst`" -Startup"
  $trg = New-ScheduledTaskTrigger -AtStartup
  $pri = New-ScheduledTaskPrincipal -UserId 'SYSTEM' -RunLevel Highest
  Register-ScheduledTask -TaskName 'PCMCP-GpuGuard' -Action $act -Trigger $trg -Principal $pri -Force | Out-Null
  Log 'registered task PCMCP-GpuGuard'
  'registered'; return
}

$s = Load-State
if ($Startup) {
  $s.bootcount = [int]$s.bootcount + 1
  Log "startup bootcount=$($s.bootcount) state=$($s.state)"
  if ($s.state -eq 'testing' -and $s.bootcount -gt [int]$s.bootcount_at_install) { Do-Revert $s 'reboot while testing' }
  else { Save-State $s }
  return
}
if ($Arm)     { $s.state='testing'; $s.published_name=$Arm; $s.test_id=$TestId; $s.bootcount_at_install=[int]$s.bootcount; Save-State $s; Log "armed $Arm test=$TestId"; 'armed'; return }
if ($Confirm) { $s.state='ok'; Save-State $s; Log 'confirmed ok'; 'confirmed'; return }
if ($Revert)  { Do-Revert $s 'manual'; 'reverted'; return }
$s | ConvertTo-Json
