[CmdletBinding()]
param(
    [string]$WorkspaceRoot = 'F:\DEV\FINN-Replay',
    [string]$VitisRoot = 'F:\PLD\Xilinx\Vitis\2022.2',
    [string]$VerilatorWrapper
)

$ErrorActionPreference = 'Stop'
$workspace = Get-Item -LiteralPath $WorkspaceRoot
$config = Get-Content -Raw -LiteralPath (Join-Path $workspace.FullName 'workspace.json') | ConvertFrom-Json
$container = $config.finn_container
$scratch = $config.finn_scratch
$finnRoot = $scratch -replace '/notebooks/enet/replay_runs$', ''
$vivado = '/tools/Xilinx/Vivado/2022.2/bin/vivado'
$hls = '/tools/Xilinx/Vitis_HLS/2022.2/bin/vitis_hls'
$xsct = Join-Path $VitisRoot 'bin/xsct.bat'
$gcc = Join-Path $VitisRoot 'gnu/aarch64/nt/aarch64-none/bin/aarch64-none-elf-gcc.exe'
if (-not $VerilatorWrapper) {
    $VerilatorWrapper = "$scratch/audit_20261201_163740_105/hardware/audit-verilator.pl"
}

function Invoke-Checked {
    param([string]$Executable, [string[]]$Arguments)
    & $Executable @Arguments
    if ($LASTEXITCODE -ne 0) {
        throw "$Executable exited with code $LASTEXITCODE"
    }
}

$timer = [Diagnostics.Stopwatch]::StartNew()
"Checked at $(Get-Date -Format o)"
"Workspace $($workspace.FullName)"
"Staged source snapshot $($config.source_commit)"
'Windows CPU export environment'
$pythonProbe = 'import sys, torch, brevitas, onnx, numpy, qonnx; print(sys.version.split()[0], torch.__version__, brevitas.__version__, onnx.__version__, numpy.__version__); print(torch.cuda.is_available())'
Invoke-Checked $config.windows_python @('-B', '-c', $pythonProbe)
"Windows workspace free space {0:N2} GiB" -f ($workspace.PSDrive.Free / 1GB)

"FINN container $container"
Invoke-Checked 'docker' @('inspect', '--format', '{{.State.Status}} {{.Config.Image}} {{.Image}}', $container)
Invoke-Checked 'docker' @('exec', $container, 'git', '-C', $finnRoot, 'rev-parse', 'HEAD')
Invoke-Checked 'docker' @('exec', $container, 'git', '--no-optional-locks', '-C', $finnRoot, 'status', '--porcelain', '--untracked-files=no')
Invoke-Checked 'docker' @('exec', $container, 'test', '-w', $scratch)
Invoke-Checked 'docker' @('exec', $container, 'df', '-h', $scratch)

'Linux Vivado, FPGA part, and Vitis HLS'
$partQuery = @'
if {[llength [get_parts -quiet xczu7ev-ffvc1156-2-e]] != 1} { exit 1 }
puts REPLAY_FPGA_PART=xczu7ev-ffvc1156-2-e
exit 0
'@
$partQuery | docker exec -i -w /tmp $container $vivado -mode tcl -nojournal -nolog -notrace
if ($LASTEXITCODE -ne 0) {
    throw 'Vivado could not load the ZCU106 FPGA part'
}
Invoke-Checked 'docker' @('exec', '-w', '/tmp', $container, $hls, '-version')

"Verilator wrapper $VerilatorWrapper"
Invoke-Checked 'docker' @('exec', $container, 'perl', $VerilatorWrapper, '--version')

"Windows Vitis $VitisRoot"
$previousVitis = $env:XILINX_VITIS
try {
    $env:XILINX_VITIS = $VitisRoot
    Invoke-Checked $xsct @('-eval', 'puts [version]; exit')
    Invoke-Checked $gcc @('--version')
} finally {
    $env:XILINX_VITIS = $previousVitis
}

'Saved model control'
& (Join-Path $workspace.FullName 'Invoke-Replay.ps1') -Step Model -Cases 1
'Preflight passed in {0:N1} seconds' -f $timer.Elapsed.TotalSeconds
