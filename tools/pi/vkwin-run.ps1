<#
  vkwin-run.ps1 - runs the visible GPU demo (vkwin.exe) on the logged-in desktop so it shows on the monitor.
  MCP shells run in a background session (window invisible), so the demo is started as an interactive,
  elevated scheduled task for the console user (elevated because \\.\V3DGpu needs an admin token).
  Usage: vkwin-run.ps1 [-Seconds 30]
#>
param([int]$Seconds = 30)
$ErrorActionPreference = 'Stop'
$g = 'C:\ProgramData\pcmcp\gpu'; $d = "$g\mesa"
& powershell -NoProfile -ExecutionPolicy Bypass -File $g\mesa-fetch.ps1 | Out-Null
if (-not (Test-Path "$d\vkwin.exe")) { throw 'vkwin.exe not in mesa package (build-mesa not run yet?)' }

# console user (the one whose desktop the monitor shows)
$line = (query user 2>&1 | Select-String 'console' | Select -First 1).Line
if (-not $line) { throw 'no console session: nobody is logged in on the Pi desktop' }
$user = ($line -replace '^\s*>?', '' -split '\s+')[0]
"console user: $user"
Remove-Item "$d\vkwin.log" -ErrorAction SilentlyContinue

$name = 'V3D-vkwin-demo'
Unregister-ScheduledTask -TaskName $name -Confirm:$false -ErrorAction SilentlyContinue
$act  = New-ScheduledTaskAction -Execute "$d\vkwin.exe" -Argument "$Seconds `"$d\vulkan_broadcom.dll`"" -WorkingDirectory $d
$prin = New-ScheduledTaskPrincipal -UserId "$env:COMPUTERNAME\$user" -LogonType Interactive -RunLevel Highest
$set  = New-ScheduledTaskSettingsSet -AllowStartIfOnBatteries -DontStopIfGoingOnBatteries -ExecutionTimeLimit (New-TimeSpan -Minutes 5)
Register-ScheduledTask -TaskName $name -Action $act -Principal $prin -Settings $set | Out-Null
Start-ScheduledTask -TaskName $name
"started, demo runs for $Seconds s on the monitor ..."
$end = (Get-Date).AddSeconds($Seconds + 40)
Start-Sleep 3
while ((Get-Date) -lt $end -and (Get-ScheduledTask -TaskName $name).State -eq 'Running') { Start-Sleep 2 }
$info = Get-ScheduledTaskInfo -TaskName $name
"task last result: 0x{0:x}" -f $info.LastTaskResult
Unregister-ScheduledTask -TaskName $name -Confirm:$false -ErrorAction SilentlyContinue
'--- vkwin.log'
Get-Content "$d\vkwin.log" -ErrorAction SilentlyContinue
