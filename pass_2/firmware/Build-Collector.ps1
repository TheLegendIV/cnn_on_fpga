[CmdletBinding()]
param(
    [Parameter(Mandatory)][string]$XsaPath,
    [string]$BitstreamPath,
    [ValidatePattern('^([0-9A-Fa-f]{64})?$')][string]$ExpectedXsaSha256,
    [Parameter(Mandatory)][string]$OutputDir,
    [Parameter(Mandatory)][string]$VitisRoot,
    [Parameter(Mandatory)][string]$Python,
    [switch]$ResumePlatform
)

$ErrorActionPreference = 'Stop'
$source = (Resolve-Path -LiteralPath (Join-Path $PSScriptRoot '../../deployment/FINN_interface/lwip_collect_results/src')).ProviderPath
$install = (Resolve-Path -LiteralPath $VitisRoot).ProviderPath
$xsct = Join-Path $install 'bin/xsct.bat'
$makeBin = Join-Path $install 'gnuwin/bin'
$make = Join-Path $makeBin 'make.exe'
$gnuBin = Join-Path $install 'gnu/aarch64/nt/aarch64-none/bin'
$nm = Join-Path $gnuBin 'aarch64-none-elf-nm.exe'
$gcc = Join-Path $gnuBin 'aarch64-none-elf-gcc.exe'
$platformTcl = Join-Path $PSScriptRoot 'Generate-Platform.tcl'
$collectorBuilder = Join-Path $PSScriptRoot 'compile_collector.py'

function Get-Sha([string]$Path) {
    (Get-FileHash -Algorithm SHA256 -LiteralPath $Path).Hash.ToLowerInvariant()
}

function Invoke-Logged([string]$Exe, [string[]]$Arguments, [string]$Log, [switch]$AllowFailure) {
    Write-Host "Running $(Split-Path $Exe -Leaf). Log: $Log"
    $ErrorActionPreference = 'Continue'
    & $Exe @Arguments *> $Log
    if ($LASTEXITCODE -ne 0 -and -not $AllowFailure) {
        throw "$Exe exited with $LASTEXITCODE. See $Log"
    }
}

function Inspect-Elf([string]$Path, [string[]]$RequiredSymbols, [string]$Log) {
    $elfBytes = [IO.File]::ReadAllBytes($Path)
    if ($elfBytes.Length -lt 64 -or [BitConverter]::ToString($elfBytes, 0, 6) -ne '7F-45-4C-46-02-01' -or
        [BitConverter]::ToUInt16($elfBytes, 16) -ne 2 -or [BitConverter]::ToUInt16($elfBytes, 18) -ne 183) {
        throw "Expected an AArch64, ELF64, little-endian executable: $Path"
    }
    Invoke-Logged $nm @('--defined-only', $Path) $Log
    foreach ($symbol in $RequiredSymbols) {
        if (-not (Select-String -Quiet -LiteralPath $Log -Pattern ('(?m)^[0-9a-fA-F]+\s+[Tt]\s+' + [regex]::Escape($symbol) + '$'))) {
            throw "Required symbol $symbol is absent in $Path"
        }
    }
    [ordered]@{
        path = $Path
        bytes = $elfBytes.Length
        sha256 = Get-Sha $Path
        architecture = 'AArch64 / ELF64'
        entry_point = ('0x{0:x}' -f [BitConverter]::ToUInt64($elfBytes, 24))
        defined_symbols_checked = $RequiredSymbols
    }
}

$sourceXsa = (Resolve-Path -LiteralPath $XsaPath).ProviderPath
foreach ($required in @($xsct, $make, $nm, $gcc, $Python, $platformTcl, $collectorBuilder, (Join-Path $source 'lscript.ld'))) {
    if (-not (Test-Path -LiteralPath $required -PathType Leaf)) { throw "Missing input or tool: $required" }
}
$sources = @(Get-ChildItem -LiteralPath $source -Filter '*.c' -File | Sort-Object Name)
if ($sources.Count -ne 13) { throw "Expected 13 collector source files. Found $($sources.Count)." }
$xsaSha = Get-Sha $sourceXsa
if ($ExpectedXsaSha256 -and $xsaSha -ne $ExpectedXsaSha256.ToLowerInvariant()) {
    throw "Incoming XSA SHA-256 mismatch: $xsaSha"
}

$run = [IO.Path]::GetFullPath($OutputDir)
if ($ResumePlatform) {
    if (-not (Test-Path -LiteralPath $run -PathType Container)) { throw "Missing run to resume: $run" }
    if (Test-Path -LiteralPath (Join-Path $run 'collector')) { throw "Collector build already started in $run" }
} else {
    if (Test-Path -LiteralPath $run) { throw "Run already exists: $run" }
    New-Item -ItemType Directory -Path $run | Out-Null
}
$xsa = Join-Path $run 'design.xsa'
$bit = Join-Path $run 'design.bit'
if (-not $ResumePlatform) { Copy-Item -LiteralPath $sourceXsa -Destination $xsa }
if ((Get-Sha $xsa) -ne $xsaSha) { throw 'Staged XSA SHA-256 verification failed.' }

Add-Type -AssemblyName System.IO.Compression.FileSystem
$bundle = [IO.Compression.ZipFile]::OpenRead($xsa)
try {
    $bits = @($bundle.Entries | Where-Object { $_.FullName -match '\.bit$' })
    if ($bits.Count -ne 1) { throw "Expected one embedded bitstream. Found $($bits.Count)." }
    $bitMember = $bits[0].FullName
    $embedded = $bits[0].Open()
    try {
        $embeddedSha = (Get-FileHash -Algorithm SHA256 -InputStream $embedded).Hash.ToLowerInvariant()
    } finally {
        $embedded.Dispose()
    }
    if (-not $ResumePlatform) { [IO.Compression.ZipFileExtensions]::ExtractToFile($bits[0], $bit) }
} finally {
    $bundle.Dispose()
}
$bitSha = Get-Sha $bit
if ($bitSha -ne $embeddedSha) { throw 'Staged bitstream differs from the bitstream embedded in the XSA.' }
if ($BitstreamPath -and (Get-Sha (Resolve-Path -LiteralPath $BitstreamPath).ProviderPath) -ne $bitSha) {
    throw 'The supplied bitstream differs from the one inside the XSA.'
}

$ws = Join-Path $run 'ws'
$platform = Join-Path $ws 'audit_zcu106'
$fsblGenerated = Join-Path $platform 'zynqmp_fsbl/fsbl_a53.elf'
$bsp = Join-Path $platform 'psu_cortexa53_0/standalone_domain/bsp'
$processor = Join-Path $bsp 'psu_cortexa53_0'
$queueLine = '#define TCP_SND_QUEUELEN (((TCP_SND_BUF + TCP_MSS - 1) / TCP_MSS) * 2)'
$macros = [ordered]@{
    NO_SYS_NO_TIMERS = '0'
    TCP_SND_BUF = '65535'
    TCP_WND = '65535'
    MEMP_NUM_TCP_SEG = '512'
}

$platformLog = Join-Path $run 'xsct-platform.log'
if (-not $ResumePlatform) {
    Push-Location -LiteralPath $run
    try {
        Invoke-Logged $xsct @($platformTcl, $xsa, $ws) $platformLog -AllowFailure
    } finally {
        Pop-Location
    }
}
$platformReady = Select-String -Quiet -SimpleMatch 'AUDIT_FIRMWARE_PLATFORM_READY' -LiteralPath $platformLog
if (-not $platformReady) {
    $fsblStage = Select-String -Quiet -SimpleMatch 'AUDIT_FSBL_STAGE_COMPLETE' -LiteralPath $platformLog
    $queueError = Select-String -Quiet -SimpleMatch 'lwip_sanity_check: WARNING: MEMP_NUM_TCP_SEG should be at least as' -LiteralPath $platformLog
    if (-not ($fsblStage -and $queueError)) {
        throw "XSCT did not finish and has a failure other than the known lwIP queue check. See $platformLog"
    }
    Write-Host 'XSCT generated the FSBL and stopped at the known lwIP queue check. Applying the queue repair and rebuilding the BSP.'
}
if (-not (Test-Path -LiteralPath $fsblGenerated -PathType Leaf)) { throw "Missing generated FSBL: $fsblGenerated" }

$lwipHeaders = @(
    (Join-Path $processor 'include/lwipopts.h'),
    (Join-Path $processor 'libsrc/lwip211_v1_8/src/contrib/ports/xilinx/include/lwipopts.h')
)
foreach ($header in $lwipHeaders) {
    $contents = [IO.File]::ReadAllText($header)
    foreach ($macro in $macros.Keys) {
        $pattern = '(?m)^#define\s+' + $macro + '\s+' + $macros[$macro] + '\s*$'
        if ($contents -notmatch $pattern) { throw "Unexpected BSP option $macro in $header" }
    }
    $queuePattern = '(?m)^#define[ \t]+TCP_SND_QUEUELEN[ \t]+[^\r\n]+'
    $queueOld = [regex]::Matches($contents, $queuePattern)
    if ($queueOld.Count -ne 1) { throw "Expected one TCP_SND_QUEUELEN definition in $header" }
    Write-Host "Patching $header"
    [IO.File]::WriteAllText($header, [regex]::Replace($contents, $queuePattern, $queueLine), [Text.UTF8Encoding]::new($false))
}

$priorPath = $env:PATH
$priorRdi = $env:RDI_PLATFORM
try {
    $env:PATH = "$gnuBin;$makeBin;$priorPath"
    $env:RDI_PLATFORM = 'win64'
    Invoke-Logged $make @('-C', $bsp, '-s', 'SHELL=CMD') (Join-Path $run 'bsp-make.log')
} finally {
    $env:PATH = $priorPath
    $env:RDI_PLATFORM = $priorRdi
}

$linkBsp = Join-Path $run 'link-bsp'
$includeDest = Join-Path $linkBsp 'bspinclude/include'
$libDest = Join-Path $linkBsp 'bsplib/lib'
New-Item -ItemType Directory -Path (Split-Path -Parent $includeDest), (Split-Path -Parent $libDest) -Force | Out-Null
Copy-Item -LiteralPath (Join-Path $processor 'include') -Destination $includeDest -Recurse
Copy-Item -LiteralPath (Join-Path $processor 'lib') -Destination $libDest -Recurse
if (-not (Select-String -Quiet -SimpleMatch $queueLine -LiteralPath (Join-Path $includeDest 'lwipopts.h'))) {
    throw 'The copied BSP lost the patched TCP send queue definition.'
}

$libLwip = Join-Path $libDest 'liblwip4.a'
$lwipSymbols = Join-Path $run 'lwip-nm.log'
Invoke-Logged $nm @('--defined-only', $libLwip) $lwipSymbols
if (-not (Select-String -Quiet -LiteralPath $lwipSymbols -Pattern '^[0-9a-fA-F]+\s+[Tt]\s+sys_check_timeouts$')) {
    throw 'Rebuilt lwIP does not export sys_check_timeouts.'
}

$hardwareMacros = @(
    'XPAR_P0_INPUT_IODMA_HLS_0_0_S_AXI_CONTROL_BASEADDR',
    'XPAR_P7_OUTPUT_IODMA_HLS_0_0_S_AXI_CONTROL_BASEADDR',
    'XPAR_AXI_LATE_MON_V1_0_0_BASEADDR'
)
$xparams = Join-Path $includeDest 'xparameters.h'
$addresses = [ordered]@{}
foreach ($symbol in $hardwareMacros) {
    $entries = @(Select-String -LiteralPath $xparams -Pattern ('^#define\s+' + $symbol + '\s+(\S+)'))
    if ($entries.Count -ne 1) { throw "The generated hardware header lacks $symbol" }
    $addresses[$symbol] = $entries[0].Matches[0].Groups[1].Value
}

$collectorDir = Join-Path $run 'collector'
Invoke-Logged $Python @('-B', $collectorBuilder, $source, $linkBsp, $collectorDir, $gnuBin) (Join-Path $run 'collector-build.log')
$collector = Join-Path $collectorDir 'audit_collector.elf'
$fsbl = Join-Path $run 'fsbl_a53.elf'
Copy-Item -LiteralPath $fsblGenerated -Destination $fsbl

$record = [ordered]@{
    status = 'built and verified offline'
    xsct_platform_log = $platformLog
    xsct_queue_check_recovered = (-not $platformReady)
    resumed_generated_platform = [bool]$ResumePlatform
    vitis_root = $install
    compiler = (& $gcc --version | Select-Object -First 1)
    source_xsa = $sourceXsa
    staged_xsa = $xsa
    xsa_bytes = (Get-Item -LiteralPath $xsa).Length
    xsa_sha256 = $xsaSha
    embedded_bit_member = $bitMember
    staged_bitstream = $bit
    bitstream_bytes = (Get-Item -LiteralPath $bit).Length
    bitstream_sha256 = $bitSha
    generated_platform = $platform
    lwip_config = $macros
    lwip_queue = $queueLine
    lwip_library_sha256 = Get-Sha $libLwip
    hardware_addresses = $addresses
    collector_sources = @(Get-ChildItem -LiteralPath $source -File | Where-Object { $_.Extension -in '.c', '.h', '.ld' } | Sort-Object Name | ForEach-Object {
        [ordered]@{ name = $_.Name; bytes = $_.Length; sha256 = (Get-Sha $_.FullName) }
    })
    fsbl = Inspect-Elf $fsbl @('XFsbl_Exit') (Join-Path $run 'fsbl-nm.log')
    collector = Inspect-Elf $collector @('main', 'sys_check_timeouts') (Join-Path $run 'collector-nm.log')
}
$manifest = Join-Path $run 'firmware-manifest.json'
$record | ConvertTo-Json -Depth 7 | Set-Content -LiteralPath $manifest -Encoding UTF8
Write-Host "Firmware verified offline. Manifest: $manifest"


