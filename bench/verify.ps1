
[CmdletBinding()]
param(
    [ValidateSet('host', 'smoke', 'full')] [string] $Level = 'host',
    [switch] $Sanitize,
    [switch] $Quiet,
    [string] $Filter,
    [string] $TestRegex,
    [ValidateSet('all','music')] [string] $Group = 'all'
)

$ErrorActionPreference = 'Stop'
if ($PSBoundParameters.ContainsKey('TestRegex') -and [string]::IsNullOrWhiteSpace($TestRegex)) {
    throw '-TestRegex must not be empty.'
}
if ($TestRegex -and ($Filter -or $Group -ne 'all')) {
    throw '-TestRegex cannot be combined with -Filter or -Group music.'
}
if ($TestRegex) {
    try { [void][regex]::new($TestRegex) }
    catch { throw "Invalid -TestRegex: $($_.Exception.Message)" }
}
$bench = Split-Path -Parent $MyInvocation.MyCommand.Path
$root  = Split-Path -Parent $bench
$cfg   = Get-Content (Join-Path $bench 'configs.json') -Raw | ConvertFrom-Json

$script:failures = @()
$script:skipped = [ordered]@{}
$script:counts = ''
$script:selectedCTestCount = $script:totalCTestCount = 0

function Say([string] $m, [string] $colour = 'Gray') {
    if (-not $Quiet) { Write-Host $m -ForegroundColor $colour }
}

function Step([string] $name) { Say "==> $name" 'Cyan' }

function Invoke-HostBench {
    Step 'host bench'

    $buildDir = Join-Path $bench ($Sanitize ? 'build-asan' : 'build')
    $sanFlag  = $Sanitize ? 'ON' : 'OFF'


    $cache = Join-Path $buildDir 'CMakeCache.txt'
    if (Test-Path $cache) {
        $cc = Select-String -Path $cache -Pattern '^CMAKE_C_COMPILER:.*=(.*)$' |
              ForEach-Object { $_.Matches[0].Groups[1].Value }
        if ($cc -and ($cc -match 'Espressif|esp-clang|riscv32-esp|xtensa-esp')) {
            Write-Host "  host bench: cached compiler is a cross-compiler" -ForegroundColor Yellow
            Write-Host "    $cc" -ForegroundColor Yellow
            Write-Host "    discarding $buildDir and reconfiguring for the host" -ForegroundColor Yellow
            Remove-Item -Recurse -Force $buildDir -ErrorAction SilentlyContinue
        }
    }

    # The build type is pinned empty: a Release or RelWithDebInfo cache left
    # in the directory defines NDEBUG, which turns every assert() in the
    # host tests into nothing, so they pass without checking anything.
    $conf = & cmake -G Ninja -S $bench -B $buildDir "-DLS_SANITIZE=$sanFlag" "-DCMAKE_BUILD_TYPE=" 2>&1
    if ($LASTEXITCODE -ne 0) {
        $script:failures += "cmake configure failed`n$($conf -join "`n")"
        return
    }

    if ($TestRegex) {
        # Let CTest resolve the regex and required fixtures before building.
        # Case filtering below remains a separate harness-only operation.
        $selectedInventory = & ctest --test-dir $buildDir --show-only=json-v1 -R $TestRegex 2>&1
        if ($LASTEXITCODE -ne 0) { throw "CTest rejected -TestRegex: $($selectedInventory -join "`n")" }
        $selectedTests = @((($selectedInventory -join "`n") | ConvertFrom-Json).tests)
        if ($selectedTests.Count -eq 0) { throw "-TestRegex matched no registered CTests: $TestRegex" }
        $allInventory = & ctest --test-dir $buildDir --show-only=json-v1 2>&1
        if ($LASTEXITCODE -ne 0) { throw "CTest inventory failed: $($allInventory -join "`n")" }
        $allTests = @((($allInventory -join "`n") | ConvertFrom-Json).tests)
        $script:selectedCTestCount = $selectedTests.Count
        $script:totalCTestCount = $allTests.Count
        Say "    CTest selection: $($selectedTests.Count)/$($allTests.Count) registered tests (including required fixtures); regex=$TestRegex" 'Cyan'
    }

    # What does not compile is a failure; the rest is built and run all the same, and run_ctest.py names the
    # tests whose program is missing or old.
    $build = & cmake --build $buildDir -- -k 0 2>&1
    if ($LASTEXITCODE -ne 0) { $script:failures += "host bench failed to build`n$($build -join "`n")" }



    $warns = $build | Select-String -Pattern 'warning:' -SimpleMatch
    if ($warns) {
        Say "    $($warns.Count) compiler warning(s):" 'Yellow'
        $warns | Select-Object -First 12 | ForEach-Object { Say "      $_" 'Yellow' }
    }














    # CTest owns the inventory: commands can be scripts and carry arguments.
    $inventory = & ctest --test-dir $buildDir --show-only=json-v1 2>&1
    if ($LASTEXITCODE -ne 0) {
        $script:failures += "ctest inventory failed`n$($inventory -join "`n")"
        return
    }
    $tests = @((($inventory -join "`n") | ConvertFrom-Json).tests)
    if ($tests.Count -eq 0) { $script:failures += 'host bench registered no tests'; return }

    # The compiler's own bin directory goes first for the run. More than one
    # libstdc++-6.dll exists on a machine with both a mingw and an ESP-IDF
    # toolchain - Git for Windows ships one too, ahead of C:\mingw64 on a
    # git-bash PATH - and a C++ suite that loads the wrong one dies with
    # 0xC0000139 before main(), printing nothing. Only the .cpp suites link
    # it, which is what made this look like a flake in seven fixed tests.
    $pathWas = $env:PATH
    $ccLine = Select-String -Path (Join-Path $buildDir 'CMakeCache.txt') `
                            -Pattern '^CMAKE_C_COMPILER:.*=(.*)$' |
              ForEach-Object { $_.Matches[0].Groups[1].Value }
    if ($ccLine) {
        $ccDir = Split-Path -Parent ($ccLine -replace '/', '\')
        if ($ccDir -and (Test-Path $ccDir)) { $env:PATH = "$ccDir;$env:PATH" }
    }

    try {
        if (-not $Filter) {
            $countFile = Join-Path $buildDir 'test_counts.json'
            $runArgs = @((Join-Path $bench 'run_ctest.py'), '--test-dir', $buildDir, '--json', $countFile)
            if ($TestRegex) { $runArgs += @('-R', $TestRegex) }
            Remove-Item $countFile -ErrorAction SilentlyContinue
            $out = & python -u @runArgs 2>&1
            $rc = $LASTEXITCODE
            $out | ForEach-Object { Say "    $_" }
            if ($rc -ne 0) { $script:failures += "host CTest failed`n$($out -join "`n")" }
            if (Test-Path $countFile) {
                $script:counts = "; tests: $($out | Select-Object -Last 1)"
                $c = Get-Content $countFile -Raw | ConvertFrom-Json -AsHashtable
                foreach ($n in $c.skipped.Keys) { $script:skipped[$n] = $c.skipped[$n] -join '; ' }
                foreach ($n in $c.partly.Keys) { $script:skipped["$n (a part)"] = $c.partly[$n] -join '; ' }
            }
        } else {
            # Retain case filtering for harness binaries; setup scripts and
            # argument-taking upstream tests run with their registered argv.
            $tests = $tests | Sort-Object { if ($_.properties.name -contains 'FIXTURES_SETUP') { 0 } else { 1 } }
            foreach ($test in $tests) {
                $command = $test.command[0]
                $testArgs = @($test.command | Select-Object -Skip 1)
                if ($testArgs.Count -eq 0 -and $command -match 'test_.*\.exe$') { $testArgs += $Filter }
                $work = ($test.properties | Where-Object name -eq 'WORKING_DIRECTORY').value
                if (-not $work) { $work = $buildDir }
                Push-Location $work
                try { $out = & $command @testArgs 2>&1; $rc = $LASTEXITCODE }
                finally { Pop-Location }
                if ($rc -eq 0) { Say "    PASS  $($test.name)  -  $($out | Select-Object -Last 1)" 'Green' }
                elseif ($rc -eq 77) { $script:skipped[$test.name] = "$($out | Select-String '^\s*SKIP' | Select-Object -First 1)" }
                elseif ($rc -eq 3 -and $out -match 'no cases matched filter') { Say "    skip  $($test.name)  (no case matched -Filter)" 'DarkGray' }
                else { $script:failures += "$($test.name) failed`n$($out -join "`n")" }
            }
        }
    } finally { $env:PATH = $pathWas }
}

function Invoke-SpiDmaFaultCheck {
    $profile = $cfg.configs | Where-Object { $_.name -eq 't-display-p4' } | Select-Object -First 1
    if (-not $profile.idf_export) { return }
    $sdk = Split-Path -Parent $profile.idf_export
    if (-not (Test-Path (Join-Path $sdk 'components/esp_driver_spi/src/gpspi/spi_master.c'))) {
        $script:skipped['SPI DMA allocation faults'] = "no ESP-IDF sources at $sdk"
        return
    }
    Step 'SDK SPI DMA allocation faults'
    $out = & python (Join-Path $bench 'tests/test_idf_spi_dma.py') --idf $sdk 2>&1
    if ($LASTEXITCODE -ne 0) {
        $script:failures += "SDK SPI DMA fault injection failed`n$($out -join "`n")"
    }
    $out | ForEach-Object { Say "    $_" }
}

function Invoke-HeaderCxxCheck {
    Step 'headers as C++'

    $gxx = Get-Command g++ -ErrorAction SilentlyContinue
    if (-not $gxx) { $script:skipped['headers as C++'] = 'no g++'; return }

    $incs = @(
        "$root/components/lakeshark/apps/p25"
        "$root/components/lakeshark/apps/fm"
        "$root/components/lakeshark/apps/rec"
        "$root/components/lakeshark/apps/adsb"
        "$root/components/lakeshark/apps/acars"
        "$root/components/lakeshark/board"
        "$root/components/lakeshark/core"
        "$root/components/lakeshark/radio"
        "$root/components/lakeshark/dsp"
        "$root/components/mbelib"
        "$bench/shims"
    ) | Where-Object { Test-Path $_ } | ForEach-Object { "-I$_" }






    $wanted = @{}
    Get-ChildItem "$root/components/apps", "$root/main" -Include '*.cpp', '*.hpp' -Recurse -File -ErrorAction SilentlyContinue |
        ForEach-Object {
            foreach ($m in [regex]::Matches((Get-Content $_.FullName -Raw), '#include\s+"([^"]+)"')) {
                $wanted[[IO.Path]::GetFileName($m.Groups[1].Value)] = $true
            }
        }

    $headers = Get-ChildItem "$root/components/lakeshark" -Filter '*.h' -Recurse -File |
               Where-Object { $wanted.ContainsKey($_.Name) -and $_.FullName -notlike '*board*variants*' }

    $tmp  = Join-Path $env:TEMP "ls_hdr_$([guid]::NewGuid().ToString('N')).cpp"
    $bad  = 0

    foreach ($h in $headers) {






        $tu = @("#include <stdint.h>", "#include <stdbool.h>", "#include <stddef.h>",
                "#include <stdarg.h>", "#include <string.h>", "#include <stdio.h>",
                ("#include " + [char]34 + $h.FullName.Replace([char]92,[char]47) + [char]34))
        Set-Content -Path $tmp -Value $tu -Encoding UTF8



        $out = & g++ -std=gnu++2b -Wno-narrowing -fsyntax-only -x c++ @incs $tmp 2>&1
        if ($LASTEXITCODE -ne 0) {



            $real = $out | Select-String -Pattern 'error:' |
                    Where-Object { $_ -notmatch 'No such file or directory' } |



                    Where-Object { $_ -notmatch 'error: #error' }
            if ($real) {
                $bad++
                Say "    FAIL  $($h.Name)" 'Red'
                $real | Select-Object -First 4 | ForEach-Object { Say "      $_" 'Red' }
                $script:failures += "header $($h.Name) does not compile as C++`n$($real -join "`n")"
            }
        }
    }
    Remove-Item $tmp -ErrorAction SilentlyContinue

    if ($bad -eq 0) { Say "    PASS  $($headers.Count) headers compile as C++" 'Green' }
}

function Invoke-Firmware([object[]] $targets) {






    $defaultExport = $cfg.idf_export
    if ($env:IDF_PATH) { $defaultExport = Join-Path $env:IDF_PATH 'export.ps1' }




    if ($env:MSYSTEM -or $env:MSYS2_PATH_TYPE) {
        $script:failures += "the firmware build cannot run from an MSys/Mingw shell - IDF's export refuses it. Run bench/verify.ps1 from PowerShell."
        Say '    cannot build firmware from an MSys shell - run this from PowerShell' 'Red'
        return
    }

    foreach ($c in $targets) {
        Step "firmware: $($c.name)"








        $export = $defaultExport
        if (-not $env:IDF_PATH -and $c.idf_export) { $export = $c.idf_export }
        if (-not $export -or -not (Test-Path $export)) {
            $script:failures += "$($c.name): no IDF export script at '$export'. Set IDF_PATH to your ESP-IDF checkout, or fix idf_export in bench/configs.json."
            Say "    no IDF export at $export - set IDF_PATH, or fix bench/configs.json" 'Red'
            continue
        }






        $cache = Join-Path $root "$($c.dir)/CMakeCache.txt"
        if (Test-Path $cache) {
            $stale = $null



            $home_ = (Select-String -Path $cache -Pattern '^CMAKE_HOME_DIRECTORY:INTERNAL=(.*)$' |
                      Select-Object -First 1).Matches.Groups[1].Value
            if ($home_ -and ([IO.Path]::GetFullPath($home_).TrimEnd('')) -ne
                            ([IO.Path]::GetFullPath($root).TrimEnd(''))) {
                $stale = "configured for $home_"
            }





            if (-not $stale) {
                $pyLine = Select-String -Path $cache -Pattern '^PYTHON:\w+=(.*)$' | Select-Object -First 1
                if ($pyLine) {
                    $wasPy = $pyLine.Matches.Groups[1].Value









                    $idfVer = ''
                    if ($export -match 'esp-idf-v(\d+\.\d+)') { $idfVer = $Matches[1] }
                    elseif ($export -match '[\\/]v(\d+\.\d+)[\.\d]*[\\/]') { $idfVer = $Matches[1] }

                    if ($wasPy -and -not (Test-Path $wasPy)) {
                        $stale = "built with a python that is gone: $wasPy"
                    } elseif ($wasPy -and $idfVer -and $wasPy -notlike "*idf$idfVer" + "_*") {
                        $stale = "configured with $wasPy, but IDF is v$idfVer"
                    }
                }
            }

            if ($stale) {
                Say "    stale build dir ($stale) - removing" 'Yellow'
                Remove-Item (Join-Path $root $c.dir) -Recurse -Force -ErrorAction SilentlyContinue
            }
        }




        $script = @"
`$ErrorActionPreference = 'Stop'
# export.ps1 derives its virtualenv name from whichever python is first on
# PATH. A system Python 3.14 therefore sends it looking for an
# idf5.5_py3.14_env that was never created, and it fails with "virtual
# environment not found" while the real idf5.5_py3.11_env sits beside it.
# Put IDF's own interpreter in front before dotting it.
`$idfPy = Get-ChildItem 'C:/Espressif/tools/idf-python' -Directory -ErrorAction SilentlyContinue |
          Sort-Object Name -Descending | Select-Object -First 1
if (`$idfPy) { `$env:PATH = "`$(`$idfPy.FullName);`$env:PATH" }
. '$export' | Out-Null
Set-Location '$root'
# -D SDKCONFIG per build directory, or all five configs share the one
# sdkconfig at the project root and whichever built last wins for every
# board. SDKCONFIG_DEFAULTS only applies when a fresh sdkconfig is
# generated, so a shared one is never regenerated and never right.
#
# That is how build_nano came to be configured for 32 MB flash: the LCD
# built after it. Flashing the result to the 16 MB nano fails outright -
# "storage.bin will not fit" - and flashing it to a 32 MB board silently
# succeeds with the wrong app.
idf.py -B '$($c.dir)' -D SDKCONFIG='$($c.dir)/sdkconfig' -D SDKCONFIG_DEFAULTS='$($c.defaults)' -D IDF_TARGET='$($cfg.target)' build
exit `$LASTEXITCODE
"@
        $tmp = Join-Path $env:TEMP "ls_build_$($c.name)_$([guid]::NewGuid().ToString('N')).ps1"
        Set-Content -Path $tmp -Value $script -Encoding UTF8

        $out = & pwsh -NoProfile -ExecutionPolicy Bypass -File $tmp 2>&1
        $rc  = $LASTEXITCODE
        Remove-Item $tmp -ErrorAction SilentlyContinue

        if ($rc -eq 0) {
            $sz = $out | Select-String -Pattern 'bytes.*free|Project build complete' | Select-Object -Last 1
            Say "    PASS  $($c.name)" 'Green'
            # The app must fit ota_0, or an update over Wi-Fi cannot land.
            & pwsh -NoProfile -File (Join-Path $bench 'size_gate.ps1') $c.name
            if ($LASTEXITCODE -ne 0) {
                $script:failures += "firmware $($c.name) is larger than the ota_0 slot"
            }
        } else {
            Say "    FAIL  $($c.name)" 'Red'




            $errs = $out |
                Select-String -Pattern 'error:|undefined reference|multiple definition|cannot find -l|region .* overflowed|does not fit' |
                Select-Object -Unique -First 25


            if (-not $errs) { $errs = $out | Select-Object -Last 20 }
            $errs | ForEach-Object { Say "      $_" 'Red' }
            $script:failures += "firmware $($c.name) failed to build`n$($errs -join "`n")"
        }
    }
}

function Invoke-BoardRule {
    Step 'board rule'

    foreach ($f in @('tools/check_board_identity.py', 'tools/test_check_board_identity.py')) {
        if (-not (Test-Path $f)) { $script:failures += "board rule: $f is missing"; continue }
        if (Test-Path '.git') {
            $tracked = & git ls-files --error-unmatch $f 2>$null
            if (-not $tracked) {
                $script:failures += "board rule: $f exists but is not tracked by git, so CI cannot see it. Check the .gitignore negation."
            }
        }
    }

    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py) { $script:failures += 'board rule: python not on PATH'; return }

    $t = & python -m unittest discover -s tools -p test_check_board_identity.py 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0 -or $t -match 'NO TESTS RAN') {
        $script:failures += "board rule: checker tests did not pass`n$t"
    }

    $c = & python tools/check_board_identity.py 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { $script:failures += "board rule: board identity outside board/`n$c" }

    $hits = & git grep -n -E '#define[ \t]+LS_HAS_' -- components/lakeshark/board/variants 2>$null
    if ($hits) {
        $script:failures += "board rule: a variant defined an LS_HAS_* capability directly`n$($hits -join "`n")"
    }

    $hits = & git grep -n 'LS_BOARD_HAS_' -- 'components/*.c' 'components/*.h' 'components/*.cpp' 'main/*.c' 'main/*.h' 'main/*.cpp' 2>$null |
            Where-Object { $_ -notmatch '^components/lakeshark/board/' }
    if ($hits) {
        $script:failures += "board rule: LS_BOARD_HAS_* is the pre-ls_caps.h spelling, use LS_HAS_*`n$($hits -join "`n")"
    }
}


function Invoke-ModuleShadowCheck {
    Step 'module shadow'
    $py = Get-Command python -ErrorAction SilentlyContinue
    if (-not $py) { $script:failures += 'module shadow: python not on PATH'; return }
    $out = & python tools/check_module_shadow.py 2>&1 | Out-String
    if ($LASTEXITCODE -ne 0) { $script:failures += "module shadow`n$out" }
}

# The steps below use repo-relative paths (tools/, bench/quality.py); the
# release gate starts this script from its own folder, not the worktree.
Push-Location $root
try {

if ($Group -eq 'music') {
    if ($Level -ne 'host') { throw 'The music group is a targeted host-only gate.' }
    $musicBuild = Join-Path $bench 'build'
    & cmake -G Ninja -S $bench -B $musicBuild
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    & cmake --build $musicBuild --target music_tests -j 6
    if ($LASTEXITCODE) { exit $LASTEXITCODE }
    & ctest --test-dir $musicBuild -R '^test_(music_.*|tui_music)$' --output-on-failure --no-tests=error
    $musicResult = $LASTEXITCODE
    if (-not $musicResult) { Say 'VERIFY OK (group=music, host only); hardware not verified' 'Green' }
    exit $musicResult
}

$started = Get-Date

Invoke-HostBench
Invoke-SpiDmaFaultCheck
Invoke-HeaderCxxCheck
Invoke-BoardRule
Invoke-ModuleShadowCheck

Step 'regression history'
& python bench/quality.py check
if ($LASTEXITCODE -ne 0) { $script:failures += 'regression index validation failed' }
& python bench/quality.py test
if ($LASTEXITCODE -ne 0) { $script:failures += 'regression tooling tests failed' }

# Real P25 traffic through the production voice path. Counted as skipped when
# no captures are present; bench/p25_voice_check.py says how to add one.
Step 'p25 voice captures'
& python bench/p25_voice_check.py
if ($LASTEXITCODE -eq 77) { $script:skipped['p25 voice captures'] = 'no captures here (LS_P25_CAPTURES)' }
elseif ($LASTEXITCODE -ne 0) { $script:failures += 'p25 voice: a capture plays less voice than its baseline' }

if ($Level -eq 'smoke') {
    Invoke-Firmware @($cfg.configs | Where-Object { $_.name -eq $cfg.smoke })
} elseif ($Level -eq 'full') {
    Invoke-Firmware @($cfg.configs | Where-Object { $_.enabled })
}

$secs = [int]((Get-Date) - $started).TotalSeconds

if ($script:skipped.Count) {
    Say ''
    Say "skipped here ($($script:skipped.Count)):" 'Yellow'
    foreach ($n in $script:skipped.Keys) { Say "    $n  -  $($script:skipped[$n])" 'Yellow' }
}

if ($script:failures.Count -eq 0) {
    Say ""
    $testScope = $TestRegex ? "; CTest selection=$script:selectedCTestCount/$script:totalCTestCount" : ''
    Say "VERIFY OK  (level=$Level, ${secs}s$testScope$script:counts); hardware release clearance NOT established" 'Green'
    exit 0
}

Say ""
Say "VERIFY FAILED  (level=$Level, ${secs}s$script:counts)" 'Red'
foreach ($f in $script:failures) { Write-Host "--- $f" -ForegroundColor Red }
exit 1
} finally { Pop-Location }
