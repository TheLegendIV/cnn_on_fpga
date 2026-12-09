[CmdletBinding()]
param(
    [Parameter(Mandatory)]
    [ValidateSet('Assemble', 'Implement', 'StageHardware', 'Firmware', 'Discover', 'Program', 'Smoke')]
    [string]$Step,
    [ValidatePattern('^[A-Za-z0-9_]+$')][string]$RunName,
    [string]$WorkspaceRoot = 'F:/DEV/FINN-Replay',
    [string]$RunRoot,
    [string]$Container,
    [string]$LinuxScratch,
    [string]$WindowsPython,
    [string]$VitisRoot = 'F:/PLD/Xilinx/Vitis/2022.2',
    [string]$AuditRun = 'audit_20261201_163740_105',
    [string]$PartitionRoot,
    [string]$LinuxExportDir,
    [ValidateRange(1, 32)][int]$Jobs = 4,
    [string]$HardwareServer = 'tcp:localhost:3121',
    [ValidatePattern('^[A-Za-z0-9_-]+$')][string]$CableSerial,
    [string]$FirmwareDir,
    [string]$ControlXsa,
    [string]$BoardIp,
    [ValidateRange(1, 65535)][int]$Port = 7,
    [string]$Frame
)

$ErrorActionPreference = 'Stop'
if (-not $RunRoot) {
    $config = Get-Content -Raw -LiteralPath (Join-Path $WorkspaceRoot 'workspace.json') | ConvertFrom-Json
    $RunRoot = Join-Path $WorkspaceRoot 'runs'
    if (-not $Container) { $Container = $config.finn_container }
    if (-not $LinuxScratch) { $LinuxScratch = $config.finn_scratch }
    if (-not $WindowsPython) { $WindowsPython = $config.windows_python }
    if (-not $FirmwareDir) { $FirmwareDir = Join-Path $RunRoot "$AuditRun/firmware-fresh-$RunName" }
}
if (-not $Container) { $Container = 'finn_persistent' }
if (-not $LinuxScratch) { $LinuxScratch = '/home/thelegendiv/finn/notebooks/enet/replay_runs' }
if (-not $WindowsPython) { $WindowsPython = 'python' }
if ($Step -ne 'Discover' -and -not $RunName) { throw 'Supply -RunName for this step.' }
$run = Join-Path $RunRoot $RunName
$work = "$LinuxScratch/$RunName/vivado"
if (-not $FirmwareDir) { $FirmwareDir = Join-Path $run 'firmware' }

function Invoke-Checked([string]$Executable, [string[]]$Arguments) {
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) { throw "$Executable exited with code $LASTEXITCODE." }
}

function Get-Sha([string]$Path) {
    (Get-FileHash -LiteralPath $Path -Algorithm SHA256).Hash.ToLowerInvariant()
}

function Stage-Hardware([string]$ExportDir) {
    New-Item -ItemType Directory -Path $run -Force | Out-Null
    if (Test-Path -LiteralPath (Join-Path $run 'hardware')) {
        throw "The hardware handoff already exists in $run."
    }
    $stage = New-Item -ItemType Directory -Path (Join-Path $run ('hardware-' + [guid]::NewGuid().ToString('N')))
    Invoke-Checked 'docker' @('cp', "${container}:$ExportDir/.", $stage.FullName)
    $artifacts = @('design.bit', 'design.xsa', 'timing_summary.rpt', 'utilization.rpt', 'route_status.rpt')
    $files = foreach ($name in $artifacts) {
        $file = Get-Item -LiteralPath (Join-Path $stage.FullName $name)
        if ($file.Length -le 0) { throw "Empty hardware output: $($file.FullName)" }
        [ordered]@{ name = $name; sha256 = Get-Sha $file.FullName; bytes = $file.Length }
    }
    Add-Type -AssemblyName System.IO.Compression.FileSystem
    $bundle = [IO.Compression.ZipFile]::OpenRead((Join-Path $stage.FullName 'design.xsa'))
    try {
        $parts = @($bundle.Entries | Where-Object { $_.Name -like '*.bit' })
        if ($parts.Count -ne 1) { throw 'Expected exactly one bitstream embedded in the XSA.' }
        $embedded = $parts[0].Open()
        try {
            $sha = (Get-FileHash -InputStream $embedded -Algorithm SHA256).Hash.ToLowerInvariant()
            if ($sha -ne $files[0].sha256) { throw 'XSA and standalone bitstreams differ.' }
        } finally {
            $embedded.Dispose()
        }
    } finally {
        $bundle.Dispose()
    }
    [ordered]@{ container = $container; linux_export = $ExportDir; files = $files } |
        ConvertTo-Json -Depth 4 | Set-Content -Encoding UTF8 -LiteralPath (Join-Path $stage.FullName 'handoff.json')
    Rename-Item -LiteralPath $stage.FullName -NewName 'hardware'
    Write-Host "Hardware staged in $run/hardware"
}

function Invoke-Jtag([string[]]$Arguments) {
    $previous = $env:XILINX_VITIS
    try {
        $env:XILINX_VITIS = $VitisRoot
        $xsct = Join-Path $VitisRoot 'bin/xsct.bat'
        $script = Join-Path $PSScriptRoot 'board_jtag.tcl'
        # The Windows batch wrapper can return zero even when Tcl reports an error.
        $ErrorActionPreference = 'Continue'
        $output = @(& $xsct $script $HardwareServer @Arguments 2>&1 | ForEach-Object { "$_" })
        $output | Write-Host
        if ($LASTEXITCODE -ne 0 -or $output -notcontains 'BRINGUP_OK') { throw 'XSCT did not complete the JTAG step.' }
    } finally {
        $env:XILINX_VITIS = $previous
    }
}

switch ($Step) {
    'Assemble' {
        if (-not $PartitionRoot) { throw 'Supply the Linux -PartitionRoot containing GenericPartition_0 through GenericPartition_7.' }
        Invoke-Checked 'docker' @('exec', $container, 'mkdir', '-p', $work)
        foreach ($file in @('assemble_zcu106.sh', 'assemble_zcu106.tcl', 'zcu106_shell.tar.gz')) {
            Invoke-Checked 'docker' @('cp', (Join-Path $PSScriptRoot $file), "${container}:$work/$file")
        }
        Invoke-Checked 'docker' @('exec', $container, 'bash', "$work/assemble_zcu106.sh", $work, $PartitionRoot)
    }
    'Implement' {
        Invoke-Checked 'docker' @('exec', $container, 'test', '-f', "$work/ours_s_zcu106/ours_s_zcu106.xpr")
        Invoke-Checked 'docker' @('exec', $container, 'test', '!', '-e', "$work/export")
        foreach ($file in @('run_vivado_implementation.sh', 'implement_zcu106.tcl')) {
            Invoke-Checked 'docker' @('cp', (Join-Path $PSScriptRoot $file), "${container}:$work/$file")
        }
        Invoke-Checked 'docker' @('exec', $container, 'bash', "$work/run_vivado_implementation.sh", $work, "$Jobs")
        Stage-Hardware "$work/export"
    }
    'StageHardware' {
        if (-not $LinuxExportDir) { $LinuxExportDir = "$work/export" }
        Stage-Hardware $LinuxExportDir
    }
    'Firmware' {
        $buildFirmware = Join-Path $PSScriptRoot 'firmware/Build-Collector.ps1'
        if ($ControlXsa) {
            & $buildFirmware -XsaPath $ControlXsa -OutputDir $FirmwareDir -VitisRoot $VitisRoot -Python $WindowsPython
            break
        }
        $hardware = Join-Path $run 'hardware'
        $manifest = Get-Content -Raw -LiteralPath (Join-Path $hardware 'handoff.json') | ConvertFrom-Json
        $xsa = Join-Path $hardware 'design.xsa'
        $bit = Join-Path $hardware 'design.bit'
        foreach ($file in $manifest.files) {
            if ((Get-Sha (Join-Path $hardware $file.name)) -ne $file.sha256) { throw "Handoff hash mismatch: $($file.name)" }
        }
        $xsaHash = ($manifest.files | Where-Object name -eq 'design.xsa').sha256
        & $buildFirmware -XsaPath $xsa -BitstreamPath $bit -ExpectedXsaSha256 $xsaHash -OutputDir $FirmwareDir -VitisRoot $VitisRoot -Python $WindowsPython
    }
    'Discover' { Invoke-Jtag @() }
    'Program' {
        if (-not $CableSerial) { throw 'Supply -CableSerial from the Discover output.' }
        $manifest = Get-Content -Raw -LiteralPath (Join-Path $FirmwareDir 'firmware-manifest.json') | ConvertFrom-Json
        $checks = [ordered]@{
            'design.bit' = $manifest.bitstream_sha256
            'design.xsa' = $manifest.xsa_sha256
            'fsbl_a53.elf' = $manifest.fsbl.sha256
            'collector/audit_collector.elf' = $manifest.collector.sha256
        }
        $jtagArgs = @($CableSerial)
        foreach ($name in $checks.Keys) {
            $path = (Resolve-Path -LiteralPath (Join-Path $FirmwareDir $name)).ProviderPath
            if ((Get-Sha $path) -ne $checks[$name]) { throw "Firmware manifest hash mismatch: $path" }
            $jtagArgs += $path
        }
        Invoke-Jtag $jtagArgs
    }
    'Smoke' {
        if (-not $BoardIp) { throw 'Supply the IP printed by the collector on its serial console with -BoardIp.' }
        if (-not $Frame) { $Frame = Join-Path $run 'inputs/test_100_p0000_input.raw' }
        Invoke-Checked $WindowsPython @(
            '-B', (Join-Path $PSScriptRoot 'board_smoke.py'), '--ip', $BoardIp,
            '--port', "$Port", '--frame', $Frame, '--out', (Join-Path $run 'board-smoke')
        )
    }
}
