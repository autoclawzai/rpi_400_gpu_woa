# Fetches the latest mesa-latest package and runs the Vulkan triangle (first shader draw) test vktri.exe.
$g='C:\ProgramData\pcmcp\gpu'; $d="$g\mesa"
& powershell -NoProfile -ExecutionPolicy Bypass -File $g\mesa-fetch.ps1 | Out-Null
Remove-Item $g\shim.log -ErrorAction SilentlyContinue
$env:V3D_SHIM_LOG="$g\shim.log"
Push-Location $d
$p = Start-Process -FilePath "$d\vktri.exe" -ArgumentList "$d\vulkan_broadcom.dll" -RedirectStandardOutput "$g\vkt.out" -RedirectStandardError "$g\vkt.err" -NoNewWindow -PassThru
if (-not $p.WaitForExit(120000)) { 'TIMEOUT - killing'; Stop-Process -Id $p.Id -Force }
Pop-Location
"exit=0x{0:x}" -f $p.ExitCode
'--- stdout'; Get-Content $g\vkt.out
'--- stderr'; Get-Content $g\vkt.err
'--- shim.log (tail)'; Get-Content $g\shim.log -Tail 60 -ErrorAction SilentlyContinue
