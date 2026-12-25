[CmdletBinding()]
param([Parameter(Mandatory=$true)][string]$IdfPath,[switch]$Apply)
$ErrorActionPreference='Stop'
$version = 'v' + ((Select-String -Path (Join-Path $IdfPath 'tools\cmake\version.cmake') -Pattern '^set\(IDF_VERSION_(MAJOR|MINOR|PATCH) (\d+)\)' | ForEach-Object { $_.Matches[0].Groups[2].Value }) -join '.')
if ($version -notin @('v5.4.3', 'v5.5.4')) { throw "Unsupported LakeShark SDK: $version" }

# Each SDK patch is recognised by text it adds, checked on every build and
# applied only with -Apply, all-or-nothing through git apply --check.
$patches=@(
    @{ File='components/esp_system/port/soc/esp32p4/system_internal.c'
       Markers=@('HP_SYS_CLKRST_REG_RST_EN_AHB_PDMA','LP_CLKRST_RST_EN_SDMMC','HP_SYS_CLKRST_REG_RST_EN_H264')
       Patch='esp-idf-v5.4.3-p4-dma-reset.patch'
       Name='Espressif 40dd5e3 P4 restart DMA reset backport' },
    # A physical RTL-SDR unplug can deliver a second root-port event after the
    # device is freed; stock hub.c then aborts on ESP_ERR_NOT_FOUND.
    @{ File='components/usb/hub.c'
       Markers=@('after its device was freed - ignored')
       Patch='esp-idf-v5.4.3-usb-hub-freed-node.patch'
       Name='USB hub freed-device root port event fix' },
    # A bulk or control transfer whose DMA descriptor comes back failed
    # (packet or buffer error, seen streaming an RTL-SDR) asserts in the USB
    # interrupt and panics the board; this fails that one transfer instead.
    @{ File='components/usb/hcd_dwc.c'
       Markers=@('hcd_dwc_desc_errors++')
       Patch='esp-idf-v5.4.3-usb-hcd-desc-error.patch'
       Name='USB host failed-descriptor transfer error' },
    @{ File='components/sdmmc/sdmmc_cmd.c'
       Markers=@('bounce through PSRAM')
       Patch='esp-idf-v5.4.3-sdmmc-psram-bounce.patch'
       Name='SD card bounce buffer falls back to PSRAM' }
)

if ($version -eq 'v5.5.4') {
    $patches += @{ File='components/esp_driver_spi/src/gpspi/spi_master.c'
        Markers=@('buffer_to_rcv && trans_buf->buffer_to_rcv != orig_rx_buffer',
                  'Only cache synchronization requires an aligned length',
                  'Publish ownership before setup', 'A setup failure has no received data')
        Patch='esp-idf-v5.5.4-spi-dma-cleanup.patch'
        Name='SPI DMA allocation failure cleanup and small transfer alignment' }
    # An ISR-dispatch timer (the LR2021 I/Q wake) firing next to a task-dispatch
    # deadline left every task-dispatched esp_timer stopped. Espressif 1a3818087.
    $patches += @{ File='components/esp_timer/src/esp_timer.c'
        Markers=@('esp_timer_impl_claim_due_alarms')
        Patch='esp-idf-v5.5.4-esp-timer-dispatch.patch'
        Name='esp_timer task dispatch stall fix' }
    # A card that stalled inside a write left the SDMMC controller waiting for
    # that transfer for good: card, C6 (Wi-Fi, Bluetooth) and console were gone
    # until a restart. One patch for three files; the marker is in the one that
    # uses the other two.
    $patches += @{ File='components/esp_driver_sdmmc/src/sdmmc_transaction.c'
        Markers=@('sdmmc_host_recover()', 'the first error stays')
        Patch='esp-idf-v5.5.4-sdmmc-timeout-recover.patch'
        Name='SDMMC controller recovery after a transfer that never ended' }
    # On top of the one above: after a data error the end is waited for 300 ms,
    # not the command's five seconds, with the C6 waiting all the while.
    $patches += @{ File='components/esp_driver_sdmmc/src/sdmmc_transaction.c'
        Markers=@('after_error_ms')
        Patch='esp-idf-v5.5.4-sdmmc-timeout-short.patch'
        Name='SDMMC short wait after a data error' }
}

foreach($p in $patches){
    if ($version -eq 'v5.5.4') {
        if ($p.Patch -like '*p4-dma-reset*') {
            # Already upstream; verify the reset markers below.
            $p.Patch = $null
        } else {
            $p.Patch = $p.Patch.Replace('v5.4.3', 'v5.5.4')
        }
    }
    $source=Get-Content -LiteralPath (Join-Path $IdfPath $p.File) -Raw
    $missing=@($p.Markers | Where-Object { $source -notmatch [regex]::Escape($_) })
    if(!$missing.Count){Write-Host "$($p.Name) present";continue}
    if (!$p.Patch) { throw "SDK lacks its upstream P4 DMA reset sequence" }
    if(!$Apply){throw "SDK lacks the $($p.Name). Run tools/cell_lab.ps1 prepare before building."}
    $patch=Join-Path $PSScriptRoot "patches/$($p.Patch)"
    & git -C $IdfPath apply --check $patch
    if($LASTEXITCODE){throw "SDK does not match the reviewed $($p.Patch); no SDK files changed"}
    & git -C $IdfPath apply $patch
    if($LASTEXITCODE){throw "SDK patch $($p.Patch) failed"}
    Write-Host "Applied $($p.Name) to SDK"
}