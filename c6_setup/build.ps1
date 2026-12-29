# Builds C6 SETUP into c6_setup/build. Needs ESP-IDF 5.5.x (bench/idfenv.ps1 finds it).
# -For corep4x: for the M5 CoreP4X. -Proof: the image that only reads; its
# finished program is then searched for write calls (proof_check.py).
[CmdletBinding()]
param([switch] $Clean, [ValidateSet('tdp4', 'corep4x')] [string] $For = 'tdp4', [switch] $Proof,
      [switch] $Recover, [string] $Flasher, [string] $Out, [int] $Jobs = 3)
$ErrorActionPreference = 'Stop'
if ($Proof -and $Recover) { throw 'Choose either read-only proof or recovery' }
if ($Recover -and $For -ne 'tdp4') { throw 'Recovery requires the physical C6 BOOT button' }
$here = $PSScriptRoot
$repo = Split-Path -Parent $here
$flasher = if ($Flasher) { $Flasher } else { Join-Path $here 'deps\esp-serial-flasher' }
$build = if ($Out) { $Out } else { Join-Path $here 'build' }
$commit = '24997fe693ff17e6598d7eb1d37af312752100aa'   # v2.1.0

if (-not (Test-Path (Join-Path $flasher 'CMakeLists.txt'))) {
    git clone -q https://github.com/espressif/esp-serial-flasher.git $flasher
    if ($LASTEXITCODE) { throw 'clone of esp-serial-flasher failed' }
}
$have = (git -C $flasher rev-parse HEAD).Trim()
if ($have -ne $commit) {
    git -C $flasher checkout -q $commit
    if ($LASTEXITCODE) { throw "esp-serial-flasher: cannot check out $commit" }
}

if (-not $env:IDF_PATH) { . (Join-Path $repo 'bench\idfenv.ps1') }
$env:IDF_COMPONENT_MANAGER = '0'
Push-Location $here
try {
    if ($Clean -and (Test-Path $build)) { Remove-Item -Recurse -Force $build -ErrorAction SilentlyContinue }
    $defaults = if ($For -eq 'corep4x') { 'sdkconfig.defaults;sdkconfig.corep4x' } else { 'sdkconfig.defaults' }
    $py = if ($env:IDF_PYTHON_ENV_PATH) { Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe' } else { 'python' }
    & $py "$env:IDF_PATH/tools/idf.py" -B $build -D "FLASHER_SOURCE=$flasher" -D "SDKCONFIG=$build/sdkconfig" `
        -D "SDKCONFIG_DEFAULTS=$defaults" -D "C6_BOARD=$For" -D "C6_PROOF=$([int][bool]$Proof)" -D "C6_RECOVER=$([int][bool]$Recover)" reconfigure
    if ($LASTEXITCODE) { throw "configure failed ($LASTEXITCODE)" }
    # idf.py build has no limit on jobs
    & ninja -C $build -j $Jobs
    if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
    if ($Proof) {
        & $py (Join-Path $here 'proof_check.py') "$build/c6_setup.elf" "$build/c6_setup.map" "$build/c6_setup.bin"
        if ($LASTEXITCODE) { throw 'this image is not read-only: do not flash it' }
    }
} finally { Pop-Location }
