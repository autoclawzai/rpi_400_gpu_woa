# Fetches the latest mesa-latest package (vulkan_broadcom.dll + vkcompute.exe) and runs the Vulkan compute smoke test.
$g='C:\ProgramData\pcmcp\gpu'; $d="$g\mesa"
& powershell -NoProfile -ExecutionPolicy Bypass -File $g\mesa-fetch.ps1 | Out-Null
Remove-Item $g\shim.log -ErrorAction SilentlyContinue
$env:V3D_SHIM_LOG="$g\shim.log"
Push-Location $d
$p = Start-Process -FilePath "$d\vkcompute.exe" -ArgumentList "$d\vulkan_broadcom.dll" -RedirectStandardOutput "$g\vkc.out" -RedirectStandardError "$g\vkc.err" -NoNewWindow -PassThru
if (-not $p.WaitForExit(120000)) { 'TIMEOUT - killing'; Stop-Process -Id $p.Id -Force }
Pop-Location
"exit=0x{0:x}" -f $p.ExitCode
'--- stdout'; Get-Content $g\vkc.out
'--- stderr'; Get-Content $g\vkc.err
'--- shim.log (tail)'; Get-Content $g\shim.log -Tail 40 -ErrorAction SilentlyContinue
