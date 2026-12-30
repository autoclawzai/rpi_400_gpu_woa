# Fetches the latest mesa-latest package and runs the Vulkan 4x MSAA + resolve test vkmsaa.exe.
$g='C:\ProgramData\pcmcp\gpu'; $d="$g\mesa"
& powershell -NoProfile -ExecutionPolicy Bypass -File $g\mesa-fetch.ps1 | Out-Null
Remove-Item $g\shim.log -ErrorAction SilentlyContinue
$env:V3D_SHIM_LOG="$g\shim.log"
Push-Location $d
$p = Start-Process -FilePath "$d\vkmsaa.exe" -ArgumentList "$d\vulkan_broadcom.dll" -RedirectStandardOutput "$g\vkm.out" -RedirectStandardError "$g\vkm.err" -NoNewWindow -PassThru
if (-not $p.WaitForExit(120000)) { 'TIMEOUT - killing'; Stop-Process -Id $p.Id -Force }
Pop-Location
"exit=0x{0:x}" -f $p.ExitCode
'--- stdout'; Get-Content $g\vkm.out
'--- stderr'; Get-Content $g\vkm.err
'--- shim.log (tail)'; Get-Content $g\shim.log -Tail 60 -ErrorAction SilentlyContinue
