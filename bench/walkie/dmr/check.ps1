# Host-only direct build against the repository's existing DMR and AMBE sources.
param([string]$Out = (Join-Path ([IO.Path]::GetTempPath()) 'ls-star-dmr-tests'))
$ErrorActionPreference = 'Stop'
$root = (Resolve-Path "$PSScriptRoot/../../..").Path
$module = "$root/components/apps/modules/star_dmr"
$dmr = "$root/components/lakeshark/apps/dmr"
$audio = "$root/components/lakeshark/audio"
$p2 = "$root/components/p25_phase2/upstream"
$fixtures = "$root/bench/fixtures"
New-Item -ItemType Directory -Force -Path $Out | Out-Null
$includes = "-I$module", "-I$dmr", "-I$audio", "-I$p2", "-I$fixtures"
$c = @(
    "$PSScriptRoot/test_star_dmr.c", "$module/star_dmr.c", "$module/star_dmr_pcm.c", "$module/star_dmr_ambe.c",
    "$dmr/dmr_csbk.c", "$dmr/dmr_bptc.c", "$dmr/dmr_burst.c", "$dmr/dmr_emb.c", "$dmr/dmr_lc.c",
    "$dmr/dmr_sync.c", "$audio/ambe_vcw.c", "$p2/ambe.c", "$p2/mbelib.c",
    "$fixtures/dmr_gen.c"
)
$objects = foreach ($source in $c) {
    $name = [IO.Path]::GetFileNameWithoutExtension($source)
    $object = Join-Path $Out "$name.o"
    $warnings = @()
    if ($source.StartsWith($module) -or $source.StartsWith($PSScriptRoot)) {
        $warnings = '-Wall', '-Wextra', '-Werror'
    }
    & gcc -std=gnu11 -O2 $warnings $includes -c $source -o $object
    if ($LASTEXITCODE) { throw "Failed to compile $source" }
    $object
}
$exe = Join-Path $Out 'test_star_dmr.exe'
& gcc $objects -lm -o $exe
if ($LASTEXITCODE) { throw 'Failed to link StarLight DMR host test' }
& $exe
if ($LASTEXITCODE) { throw 'StarLight DMR host test failed' }
