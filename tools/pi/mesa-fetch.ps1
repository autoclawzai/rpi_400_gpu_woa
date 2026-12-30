# Downloads release mesa-latest (mesa-pkg.zip) and unpacks it to C:\ProgramData\pcmcp\gpu\mesa
$ErrorActionPreference='Stop'
$d='C:\ProgramData\pcmcp\gpu\mesa'
New-Item -ItemType Directory -Force $d | Out-Null
Invoke-WebRequest "https://github.com/autoclawzai/rpi_400_gpu_woa/releases/download/mesa-latest/mesa-pkg.zip?t=$([guid]::NewGuid())" -OutFile "$d\mesa-pkg.zip" -UseBasicParsing
Expand-Archive "$d\mesa-pkg.zip" $d -Force
Get-ChildItem $d | Select Name,Length | Format-Table -Auto | Out-String
