param(
    [Parameter(Mandatory=$true)][string]$AdkApp,
    [Parameter(Mandatory=$true)][string]$BlueLabApp,
    [Parameter(Mandatory=$true)][string]$Python27Dir,
    [string]$Python3 = "python"
)
$ErrorActionPreference = 'Stop'
$root = $PSScriptRoot
$adk = (Resolve-Path $AdkApp).Path
$bl = (Resolve-Path $BlueLabApp).Path
$py27 = (Resolve-Path $Python27Dir).Path
if (!(Test-Path "$py27\python.exe")) { throw "Python 2.7 interpreter not found" }
$builder = Join-Path $bl 'xide\bin\xipbuild.exe'
if (!(Test-Path $builder)) { throw "xipbuild.exe not found" }
& $Python3 (Join-Path $root 'tools\apply_uart.py') --adk-app $adk --check
if ($LASTEXITCODE -ne 0) { throw "UART patch validation failed" }
& $Python3 (Join-Path $root 'tools\apply_uart.py') --adk-app $adk --apply
if ($LASTEXITCODE -ne 0) { throw "UART patch application failed" }
$old = $env:PATH
try {
    $env:PATH = "$py27;$old"
    & $builder -b -n QCC3003 (Join-Path $adk 'apps\sink\headset_qcc300x.xip')
    if ($LASTEXITCODE -ne 0) { throw "QCC3003 build failed: $LASTEXITCODE" }
} finally { $env:PATH = $old }
