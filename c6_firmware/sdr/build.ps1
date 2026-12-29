# Builds the coprocessor image with the receiver's session (stage 1: who it is
# and its memory, no looks). ESP-Hosted 2.12.9 slave + c5_firmware/ls_promisc.c
# + this folder, target esp32c6, ESP-IDF 5.5.4. Writes nothing to any board.
#   -Hosted  managed_components/espressif__esp_hosted of a firmware build
#   -Out     an empty or earlier output folder outside the repo
#   -Parts   the ESP-IDF component cache with the four console parts the slave
#            names; they are taken from there, nothing is fetched
[CmdletBinding()]
param([Parameter(Mandatory)] [string] $Hosted, [Parameter(Mandatory)] [string] $Out, [int] $Jobs = 3, [switch] $Capture,
    [string] $Parts = "$env:LOCALAPPDATA\Espressif\ComponentManager\Cache\service_d92d8f1e")
$ErrorActionPreference = 'Stop'
$repo = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
if (-not (Select-String -Path "$Hosted\idf_component.yml" -Pattern "version:\s*['`"]?2\.12\.9" -Quiet)) { throw 'this is not ESP-Hosted 2.12.9' }
$src = Join-Path $Out 'src'
if (-not (Test-Path "$src\slave\main\ls_c6sdr.c")) {
    New-Item -ItemType Directory -Force $src | Out-Null
    Copy-Item -Recurse -Force "$Hosted\*" $src -Exclude "*.pem"
    Add-Content "$src\slave\sdkconfig.defaults.esp32c6" "`n# Wi-Fi monitor forwarder and receiver session`nCONFIG_ESP_HOSTED_ENABLE_PEER_DATA_TRANSFER=y"
}
# Reapply the current integration when reusing an output directory.
foreach ($f in 'CMakeLists.txt', 'esp_hosted_coprocessor.c', 'protocomm_pserial.c') {
    [IO.File]::WriteAllText("$src\slave\main\$f", [IO.File]::ReadAllText("$Hosted\slave\main\$f").Replace("`r`n", "`n"))
}
$patch = "$src/slave.patch"
[IO.File]::WriteAllText($patch, [IO.File]::ReadAllText("$PSScriptRoot/slave.patch").Replace("`r`n", "`n"))
Push-Location "$src\slave"
try {
    git apply $patch
    if ($LASTEXITCODE) { throw 'slave.patch does not fit' }
} finally { Pop-Location }
$local = [ordered]@{ 'iperf' = 'espressif__iperf_0.1.4_*'; 'iperf-cmd' = 'espressif__iperf-cmd_0.1.4_*'
    'ping-cmd' = 'esp-qa__ping-cmd_1.0.0_*'; 'wifi-cmd' = 'esp-qa__wifi-cmd_0.2.12_*' }
foreach ($n in $local.Keys) {
    if (Test-Path "$src\slave\components\$n") { continue }
    $from = @(Get-ChildItem -Directory $Parts -Filter $local[$n])
    if ($from.Count -ne 1) { throw "$n is not in $Parts" }
    New-Item -ItemType Directory -Force "$src\slave\components\$n" | Out-Null
    Copy-Item -Recurse -Force "$($from[0].FullName)\*" "$src\slave\components\$n" -Exclude 'idf_component.yml', 'examples'
}
Set-Content "$src\slave\main\idf_component.yml" "dependencies:`n  cmd_system:`n    path: `${IDF_PATH}/examples/system/console/advanced/components/cmd_system"
$cm = [IO.File]::ReadAllText("$src\slave\CMakeLists.txt")
if ($cm -notmatch 'iperf-cmd') {
    [IO.File]::WriteAllText("$src\slave\CMakeLists.txt", $cm.Replace('set(COMPONENTS esp_timer ', 'set(COMPONENTS iperf iperf-cmd ping-cmd wifi-cmd esp_timer '))
}
Copy-Item -Force "$repo\c5_firmware\ls_promisc.c", "$PSScriptRoot\ls_c6sdr.c", "$PSScriptRoot\ls_c6sdr.h", "$PSScriptRoot\ls_c6sdr_esp.c",
    "$PSScriptRoot\ls_c6sdr_esp.h", "$repo\components\lakeshark\radio\c6_sdr_wire.h" "$src\slave\main"
if ($Capture -and !(Select-String "$src/slave/sdkconfig.defaults.esp32c6" -Pattern '^CONFIG_ESP_PHY_ENABLE_CERT_TEST=y' -Quiet)) {
    Add-Content "$src/slave/sdkconfig.defaults.esp32c6" "`nCONFIG_ESP_PHY_ENABLE_CERT_TEST=y"
}
Set-Content "$src/slave/main/ls_sdr_mode.h" "#define LS_SDR_CAPTURE $([int][bool]$Capture)"
if ($Capture) {
    Copy-Item -Force "$PSScriptRoot/ls_c6_radio.inc" "$src/slave/main"
}
$mainCmake = "$src/slave/main/CMakeLists.txt"
$link = 'target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=chip_v7_set_chan_ana")'
$base = [IO.File]::ReadAllText($mainCmake).Replace($link, '').TrimEnd()
$guard = 'target_link_libraries(${COMPONENT_LIB} INTERFACE "-Wl,--wrap=ram_start_tx_tone_step")'
$base = $base.Replace($guard, '').TrimEnd()
if ($Capture) { $base += "`n$link`n$guard" }
[IO.File]::WriteAllText($mainCmake, "$base`n")
if (-not $env:IDF_PATH) { . (Join-Path $repo 'bench\idfenv.ps1') }
$env:IDF_TARGET = 'esp32c6'
$env:IDF_COMPONENT_REGISTRY_URL = 'http://127.0.0.1:9'   # a missing part is an error, not a download
$py = if ($env:IDF_PYTHON_ENV_PATH) { Join-Path $env:IDF_PYTHON_ENV_PATH 'Scripts/python.exe' } else { 'python' }
Push-Location "$src\slave"
try {
    & $py "$env:IDF_PATH/tools/idf.py" -B "$Out\build" -D IDF_TARGET=esp32c6 -D "SDKCONFIG=$Out/build/sdkconfig" reconfigure
    if ($LASTEXITCODE) { throw "configure failed ($LASTEXITCODE)" }
    & ninja -C "$Out\build" -j $Jobs
    if ($LASTEXITCODE) { throw "build failed ($LASTEXITCODE)" }
    & $py "$env:IDF_PATH/tools/idf.py" -B "$Out\build" -D "SDKCONFIG=$Out/build/sdkconfig" size
    $mode = @()
    if ($Capture) { $mode += '--capture' }
    & $py "$PSScriptRoot/verify_image.py" "$Out/build" @mode
    if ($LASTEXITCODE) { throw 'C6 image safety checks failed' }
    Get-FileHash "$Out\build\network_adapter.bin" | Format-List Hash, Path
} finally { Pop-Location }
