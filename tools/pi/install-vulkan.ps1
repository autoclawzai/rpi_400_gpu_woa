<#
  install-vulkan.ps1 - installs the Vulkan stack for the V3D GPU (needs the v3d.sys driver already installed).
    * downloads mesa-pkg.zip (v3dv ICD) and loader-pkg.zip (vulkan-1.dll, vkenum.exe, vulkaninfo.exe) from the repo releases
    * extracts to C:\Program Files\V3D, writes the ICD manifest, registers it in HKLM\SOFTWARE\Khronos\Vulkan\Drivers
    * -SystemLoader : also copies vulkan-1.dll to System32 so any native ARM64 app finds the loader (default: off, app-local only)
    * -Uninstall    : removes the registry entry and the install folder
  Never touches network adapters, never reboots.
  Usage: install-vulkan.ps1 [-SystemLoader] [-Uninstall] [-SkipTest]
#>
param([switch]$SystemLoader, [switch]$Uninstall, [switch]$SkipTest, [string]$Repo = 'autoclawzai/rpi_400_gpu_woa')
$ErrorActionPreference = 'Stop'
$dir = Join-Path $env:ProgramFiles 'V3D'
$key = 'HKLM:\SOFTWARE\Khronos\Vulkan\Drivers'
$json = Join-Path $dir 'v3d_icd.json'

if ($Uninstall) {
  if (Test-Path $key) { (Get-Item $key).Property | ? { $_ -like "$dir*" } | % { Remove-ItemProperty -Path $key -Name $_ -ErrorAction SilentlyContinue; "removed registry entry $_" } }
  $sys = Join-Path $env:windir 'System32\vulkan-1.dll'
  if ((Test-Path $sys) -and (Test-Path "$dir\.system-loader")) { Remove-Item $sys -Force; 'removed System32\vulkan-1.dll' }
  if (Test-Path $dir) { Remove-Item $dir -Recurse -Force; "removed $dir" }
  return
}

[Net.ServicePointManager]::SecurityProtocol = 'Tls12'
$tmp = Join-Path $env:TEMP 'v3dvk'
Remove-Item $tmp -Recurse -Force -ErrorAction SilentlyContinue
New-Item -ItemType Directory -Force $tmp, $dir | Out-Null
foreach ($p in @(@('mesa-latest', 'mesa-pkg.zip'), @('loader-latest', 'loader-pkg.zip'))) {
  $url = "https://github.com/$Repo/releases/download/$($p[0])/$($p[1])"
  "download $url"
  Invoke-WebRequest $url -OutFile (Join-Path $tmp $p[1]) -UseBasicParsing
  Expand-Archive (Join-Path $tmp $p[1]) $dir -Force
}

# ICD manifest (absolute path; the loader reads api_version only as a hint)
$lib = (Join-Path $dir 'vulkan_broadcom.dll') -replace '\\', '\\'
$manifest = '{ "file_format_version": "1.0.0", "ICD": { "library_path": "' + $lib + '", "api_version": "1.3.0" } }'
Set-Content -Path $json -Value $manifest -Encoding ASCII
"manifest: $json"

# register it (the value NAME is the manifest path, data 0 = enabled)
if (-not (Test-Path $key)) { New-Item -Path $key -Force | Out-Null }
New-ItemProperty -Path $key -Name $json -Value 0 -PropertyType DWord -Force | Out-Null
"registered in $key"

if ($SystemLoader) {
  Copy-Item (Join-Path $dir 'vulkan-1.dll') (Join-Path $env:windir 'System32\vulkan-1.dll') -Force
  Set-Content "$dir\.system-loader" 'copied'
  'vulkan-1.dll copied to System32'
}

if (-not $SkipTest) {
  $ErrorActionPreference = 'Continue'      # native tools write warnings to stderr; do not treat them as errors
  Push-Location $dir
  '--- vkenum.exe'
  cmd /c "`"$dir\vkenum.exe`" 2>&1"
  "exit=$LASTEXITCODE"
  if (Test-Path "$dir\vulkaninfo.exe") { '--- vulkaninfo --summary'; cmd /c "`"$dir\vulkaninfo.exe`" --summary 2>&1"; "exit=$LASTEXITCODE" }
  Pop-Location
}
