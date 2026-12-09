# Replay commands for our Ours-S INT8 workspace

For the original training, quantization, FINN, Vivado, and Vitis interfaces, see [How the student drove the toolchain](student_toolchain.md).

This guide covers Pass 1 and Pass 2 through input preparation. The recorded commands come from the lesson notes and run logs. Where a discussion only retained the evidence files, the guide gives commands that reopen the same evidence. The December 1 audit produced several artifacts we inspected during the lessons. Its build record is linked separately. [Pass 1 learning log](pass_1_learning_log.md) · [Pass 2 runbook](pass_2/README.md) · [December 1 audit](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/AUDIT.md)

## Set up the terminal

Use the VS Code PowerShell terminal. These names keep the commands short. They point at the source checkout, the frozen replay workspace, the offline audit, and our active Pass 2 run.

```powershell
$repo = 'C:\DEV\repos\LightM-UNet'
$replay = 'F:\DEV\FINN-Replay'
$audit = Join-Path $replay 'runs\audit_20261201_163740_105'
$run = Join-Path $replay 'runs\pass2_20261207_102318_159'
Set-Location $repo
$py = Join-Path $repo '.venv\Scripts\python.exe'
$launcher = Join-Path $replay 'Invoke-Replay.ps1'
```

`Set-Location` establishes how relative paths such as `.\pass_2` resolve. `Join-Path` constructs a path. `& $py` runs the executable named by a variable. `-B` tells Python to skip writing bytecode caches and `-X utf8` selects UTF-8 mode. Options after the `.py` filename belong to that script. For scripts with a command-line parser, `--help` shows their inputs and defaults.

| Location | What happens there |
| --- | --- |
| `C:\DEV\repos\LightM-UNet` | Working source, the Windows CPU virtual environment, and our teaching scripts in `pass_1_examples/` and `pass_2/`. |
| `F:\DEV\FINN-Replay\repo` | Staged source snapshot, checkpoints, prepared dataset, and reference build files. `workspace.json` tells the launcher which Python, Docker container, and Linux scratch directory to use. |
| `F:\DEV\FINN-Replay\baseline` and `runs` | The preserved graph and hardware plan in `baseline`. Logs, inputs, and outputs for each recorded attempt in `runs`. |
| `finn_persistent` | Linux Python and the patched FINN source, plus Vivado and Vitis HLS. Its paths start with `/home/thelegendiv/finn` or `/tools/Xilinx`. The WSL disk backing the project is on F:. |
| `F:\PLD\Xilinx\Vitis\2022.2` | The Windows installation that builds programs for the board's Arm processor. |

`docker exec` starts a process inside the running container. Options such as `-w` and `-e` set that process's Linux working directory and environment. For FINN Python, `-e HOME=/tmp/home_dir` makes the recovered Python package setup visible. With `-i` and a PowerShell pipe, the process also receives text on standard input. A Windows path passed as an argument stays a Windows path. To use a file inside Linux, give the program its Linux path or stream the content explicitly, as in Stage 08. [Workspace configuration](/F:/DEV/FINN-Replay/workspace.json) · [FINN environment notes](dataflow/README.md#environment)

## What the repository files do

| Where to look | What you will find |
| --- | --- |
| `enet/nnunetv2/nets/` and `nas/slurm/` | Python classes describe how the model is wired. The `.job` files set up the historical Slurm training jobs, choose a trainer, and specify which checkpoint to start from. |
| `ILP/configs/` and `ILP/artifacts/` | Architecture settings and saved JSON plans. A precision JSON sets bit widths. A folding/FIFO JSON tells the hardware build how much work to do in parallel and how to configure streaming buffers. |
| `dataflow/` and `dataflow/builds/<variant>/` | Shared export verification and build logic at the top level, and variant-specific exporters, launchers, and saved results in the variant folders. Start with the script for the INT8 max-throughput variant we are tracing. |
| `deployment/img_intf/` and `deployment/FINN_interface/` | The Python encoder and PC-side protocol code, and the Vivado/Vitis projects and firmware for the board. The Pass 2 preparation script borrows the encoder without opening a network connection. |
| `pass_1_examples/`, `pass_2/`, and `report/` | Small commands for the lessons, repeatable rebuild steps, and the tables and plots used to discuss results. |

| File | How it is used |
| --- | --- |
| `.py`, `.ps1`, `.sh`, `.tcl` | Python does the data and model work. PowerShell and Bash launch tools and organize runs. Tcl issues commands inside Vivado or Vitis. |
| `.pth`, `.onnx`, `.onnx.data`, `.npz` | PyTorch loads the checkpoint into a model class. ONNX describes a standalone graph and can refer to tensor bytes in a sidecar. A reference NPZ contains arrays such as one encoded input, a PyTorch prediction, and a ground-truth mask for comparison. |
| `.png`, `.raw` | PNG can show the image or annotation. A raw file carries bytes without its own dimensions or labels. The manifest or the receiving tool supplies the interpretation. An input frame and an output class mask can both be 262,144 bytes. |
| `.json`, `.csv`, `.log`, `.rpt` | Configuration or manifests, result tables, process output, and tool reports. Use `Get-Content` to read text, `ConvertFrom-Json` and `Import-Csv` for structured fields, and `rg -n` to find a key or node name with its line number. |
| `component.xml`, `.bit`, `.xsa`, `.elf` | Vivado discovers a packaged hardware block through its descriptor. The bitstream programs the FPGA. The XSA describes the hardware for the software tools. The ELF is executable code for the board's processor. |

The Pass 1 Python files are small lesson entry points with specific checkpoint and case choices. For example, `check_quantized_export.py` needs the graph path from `inspect_onnx.py` and the case settings from the FP32 example. The underlying model, encoding, and verification code live in their respective project folders above. The Pass 2 scripts give each step explicit run inputs and destinations.

When opening a Python entry point, start with the argument parser and `main()`. Then follow the paths it opens, the project functions it imports, and the lines that write files. `Path(__file__)` starts from the script's location. A relative path on the command line starts from the terminal's working directory. In `prepare_inputs.py`, the import path deliberately points at `deployment/` in the staged F: repo, so it uses the encoder from the snapshot being replayed.

## Pass 1 commands

### Opening environment checks

```powershell
& $launcher -Step Model -Cases 1
& $launcher -Step Host
```

- `Model` opens the preserved QONNX graph in the Docker runtime. It uses one encoded image and its PyTorch prediction from the saved reference NPZ. Look for `VERIFY OK` and the pixel agreement. It ran at **99.8962%**.
- `Host` runs two Windows Python `unittest` modules under `deployment/img_intf/test/`. They use localhost servers to exercise the protocol. The separate run passed **29 tests**. `-Step Verify` asks the launcher to do both checks, which is how an earlier combined run exposed an intermittent timing assertion. [Model log](/F:/DEV/FINN-Replay/runs/pass-1-Model.log) · [Host log](/F:/DEV/FINN-Replay/runs/pass-1-Host.log) · [Launcher](/F:/DEV/FINN-Replay/Invoke-Replay.ps1)

### 01 Read the task and model-choice evidence

The lesson reviewed an existing case 279 overlay, the model benchmark, and the architecture experiments. These are replay commands for the evidence files. `Import-Csv` turns table rows into PowerShell objects. `Get-Item` resolves the saved overlay so it can also be opened from VS Code.

```powershell
Get-Item .\report\sw\dataset_overlay\arcade_test_overlay_test_279_p0000.png
Import-Csv .\report\sw\ablation.csv | Select-Object -First 5
Get-Content (Join-Path $audit 'claims\audit-completeness\benchmark_selection_and_background_baseline.json')
```

The overlay has a separate replay option. The script reads an image and its class-ID annotation and blends the labels over grayscale pixels. `--out` gives it a new PNG destination. [Model-choice notes](pass_1_learning_log.md#01-angio-task-and-model-choice) · [Overlay script](report/sw/dataset_overlay/plot_arcade_overlay.py)

```powershell
& $py -B .\report\sw\dataset_overlay\plot_arcade_overlay.py `
    --case test_279_p0000 --out (Join-Path $env:TEMP 'arcade-test-279-overlay.png')
```

### 02 Read the FP32 training record

```powershell
Get-Content .\data\nnUNet_raw\Dataset509_ARCADE_1x1_4c\splits_final.json
Select-String -Path .\nas\slurm\stage_12_dense_relu_warmstart150ep.job -Pattern 'nnUNetv2_train'
```

The split file gives training and validation case IDs. The job shows the historical call to `nnUNetv2_train` with Dataset509, 2D configuration, fold 0, the ENet trainer, and earlier weights passed with `-pretrained_weights`. It ran in the training environment and saved `checkpoint_best.pth`. Our lesson read the job and saved results, and carried the checkpoint into CPU inference. [Training notes](pass_1_learning_log.md#02-train-the-floating-point-model) · [Historical training job](nas/slurm/stage_12_dense_relu_warmstart150ep.job#L142)

### 03 Run one image through saved FP32 weights

```powershell
& $py -B .\pass_1_examples\run_saved_weights.py
```

Windows Python loads test 279 and the staged FP32 checkpoint. The script instantiates the ENet class using the saved architecture config, loads the checkpoint's learned tensors, normalizes the image, and runs two forwards. It picks the highest-scoring class per pixel, compares the two predictions for repeatability, and computes Dice against the annotation. It refreshes `comparison.png`, `predicted_mask.png`, and `metrics.json` in `pass_1_examples/saved_weights/`. [FP32 example](pass_1_examples/run_saved_weights.py) · [Saved outputs and interpretation](pass_1_learning_log.md#03-run-one-image-through-saved-weights)

### 04 Open the INT8 graph

```powershell
$export = Join-Path $replay 'repo\dataflow\builds\replay_cpu_export_20261201_163818_618\outputs'
$graph = Join-Path $export 'quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in.onnx'
netron --host 127.0.0.1 --port 8765 $graph
```

Netron serves the graph on this PC at `http://127.0.0.1:8765/`. Search for `Conv_0` or `Concat_0` to see which tensors enter and leave. Keep the matching `.onnx.data` file beside the graph. Use a second terminal or stop the viewer before running terminal commands in the same one.

```powershell
& $py -B .\pass_1_examples\inspect_onnx.py Quant_0 Conv_0 MaxPool_0 Concat_0
```

The Python inspector opens the graph structure, builds a lookup of tensor producers, and prints the shape and origin of each selected node's inputs and outputs. Its optional `--model` takes a different graph. This is a structure read with no prediction output. Netron and the inspector opened the December 1 INT8 graph, while Stage 03 used the FP32 checkpoint. [Graph walkthrough](pass_1_learning_log.md#04-read-an-onnx-graph) · [Inspector](pass_1_examples/inspect_onnx.py)

### 05 Inspect uniform quantization

```powershell
& $py -B .\pass_1_examples\inspect_onnx.py Quant_0 Quant_90 Conv_0
$bits = Get-Content -Raw .\ILP\artifacts\S12_dense_bilinear_512_uniform_v1\layer_bits_SITES_uniform_int8.json | ConvertFrom-Json
$bits.layer_weight_bits.PSObject.Properties | Group-Object Value
$bits.layer_act_bits.PSObject.Properties | Group-Object Value
```

These are replay commands for the quantizer and assignment discussion. The node inspector locates the weight quantizer and the activation quantizer feeding the convolution. The JSON queries tally the bit widths for all assigned weight and activation sites. For the numeric example we examined the graph's stored weight and scale, then divided and rounded to get code 86. The graph metadata and the stored tensor values answer different questions. [Worked quantization example](pass_1_learning_log.md#05-add-uniform-quantization-with-brevitas) · [INT8 assignments](ILP/artifacts/S12_dense_bilinear_512_uniform_v1/layer_bits_SITES_uniform_int8.json)

To get the same numbers directly, load the graph with its companion tensor file. This short equivalent opens the first weight quantizer's two relevant input tensors and prints the first stored weight, its scale, and the rounded code. It uses `$graph` from Stage 04.

```powershell
@'
import sys
import onnx
from onnx.numpy_helper import to_array

model = onnx.load(sys.argv[1])
quant = next(node for node in model.graph.node if node.name == 'Quant_0')
tensors = {tensor.name: tensor for tensor in model.graph.initializer}
weight = float(to_array(tensors[quant.input[0]]).flat[0])
scale = float(to_array(tensors[quant.input[1]]).item())
print(weight, scale, round(weight / scale))
'@ | & $py -B - $graph
```

The calibration and QAT commands belong to the historical Slurm job. It selected INT8, ran the calibration script on 1,200 development images, and fed the calibrated checkpoint to the trainer for 15 epochs. A separate December audit ran CPU calibration and saved its arguments and result. The lesson used those records and the checkpoint the student had already trained. [Historical command lines](nas/slurm/qat_12_dense_relu_warmstart150ep_bilinear_uniform_int468_ft15ep_array.job#L105) · [CPU calibration arguments and result](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/calibration-int8/result.json)

### 06 Read mixed-precision and synthesis records

```powershell
$mixed = '.\ILP\artifacts\S12_512_ablation_v2\cap40_fps150\mixed_468'
Get-Content -Raw (Join-Path $mixed 'layer_bits_SITES_mixed_468.json') | ConvertFrom-Json
rg -n 'regular1\.0\.reduce\.0' (Join-Path $mixed 'layer_bits_folding_mixed_468.json')
Import-Csv .\report\hw\constrained_builds\synth_utilization.csv | Select-Object -First 5
Import-Csv (Join-Path $audit 'software\precision-comparison.csv')
```

These reopen evidence from the lesson. The site file gives the bit widths. The folding file gives the hardware settings for a specific layer. The CSVs provide the saved synthesis and accuracy comparisons. We looked up the uniform INT8 counterparts and the routed timing reports to see where counts and clock estimates came from. This was an inspection of completed experiments. [Mixed-precision notes and evidence paths](pass_1_learning_log.md#06-choose-mixed-precision)

### 07 Compare PyTorch INT8 with the existing QONNX graph

```powershell
& $py -B -X utf8 .\pass_1_examples\check_quantized_export.py
```

The entry script rebuilds the INT8 PyTorch model from its checkpoint and bit assignments, uses the board encoder on test 279, and saves the encoded input, PyTorch class map, and annotation as `pass_1_examples/quantized_export/test_279_p0000_reference.npz`. Shared `dataflow/verify_export.py` runs the existing ONNX graph in QONNX, converts its scores to class labels, and compares the two masks and their Dice. We captured the terminal output in `parity.log`. Agreement was **99.9657%**. [Check script](pass_1_examples/check_quantized_export.py) · [Shared verifier](dataflow/verify_export.py#L143) · [Parity log](pass_1_examples/quantized_export/parity.log)

The earlier audit used a separate command to **create** a graph. The launcher copies the variant-specific Brevitas exporter into a timestamped build folder, then runs it with the Windows Python. `-Cases 1` selects one validation example for export verification. That audit check used `val_5_p0000`. It wrote the graph, companion tensor data, convolution order, and reference NPZ under its new `outputs` directory. This is the audit command record. [Exporter](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/finn_export_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep.py) · [Actual audit output](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/fresh-int8-export.log)

```powershell
& $launcher -Step Export -Cases 1
```

### 08 Inspect the existing hardware handoff

```powershell
Get-Content -Raw .\pass_1_examples\inspect_finn_handoff.py |
    docker exec -i -e HOME=/tmp/home_dir finn_persistent python3 -B -
```

`Get-Content -Raw` reads the Python source as text. `python3 -` executes Python read from standard input. The script runs **inside Linux**, reads the December 1 audit graphs and IP descriptors, and prints the input/output shapes and the eight packaged IP names. It found `LabelSelect` in partition 7. The partition files in this command had already been generated and simulated by the audit. [FINN inspection script](pass_1_examples/inspect_finn_handoff.py) · [Audit build record](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/AUDIT.md)

```powershell
& $py -B -X utf8 (Join-Path $audit 'claims\system-export-verifier\verify_vivado_export.py') `
    --export-dir (Join-Path $audit 'fresh-system-handoff')
$readelf = 'F:\PLD\Xilinx\Vitis\2022.2\gnu\aarch64\nt\aarch64-none\bin\aarch64-none-elf-readelf.exe'
& $readelf -h (Join-Path $audit 'firmware-fresh\fsbl_a53.elf')
& $readelf -h (Join-Path $audit 'firmware-fresh\collector\audit_collector.elf')
```

The Windows verifier reads the XSA, bitstream, and implementation reports and prints JSON checks. It confirmed the bitstream embedded in the XSA matches the standalone bitstream. `readelf -h` reads the executable headers and reported AArch64 for both programs. We used `Get-FileHash` to compare firmware and XSA files with their recorded fingerprints. [Vivado verification](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/claims/system-export-verifier/fresh-system-verification.json) · [Firmware manifest](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/firmware-fresh/firmware-manifest.json)

## Pass 2 through the current stopping point

### 01 Prepare the environment and make a run folder

The preflight is a PowerShell launcher. It reads `workspace.json`, calls the relevant Windows and Linux tools, and stops if a tool reports failure. We created a timestamped directory under `runs` and captured the terminal output there. To repeat the same setup in another run, use this command block. `New-Item` creates the directory, and `Tee-Object` displays the output while saving it. The original run is still the directory held in `$run`.

```powershell
$tag = 'pass2_' + (Get-Date -Format 'yyyyMMdd_HHmmss_fff')
$newRun = (New-Item -ItemType Directory -Path (Join-Path $replay "runs\$tag")).FullName
& .\pass_2\Test-ReplayEnvironment.ps1 *>&1 |
    Tee-Object -FilePath (Join-Path $newRun 'preflight.log')
```

The script defaults to our recovered paths. `-WorkspaceRoot`, `-VitisRoot`, and `-VerilatorWrapper` let another operator point it at their installation. Here are the checks behind that one command. [Preflight script](pass_2/Test-ReplayEnvironment.ps1) · [Saved log](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159/preflight.log)

| What the launcher calls | What you learn from it |
| --- | --- |
| `Get-Content -Raw workspace.json \| ConvertFrom-Json` | Read the machine's path settings. This is how the script finds the Python executable, staged repo, and Linux workspace. |
| Windows `python.exe -B -c '<imports and version prints>'` | Run an inline Python statement. Import PyTorch, Brevitas, ONNX, NumPy, and QONNX to check that the export environment can load them. |
| `docker inspect`, `docker exec ... git rev-parse HEAD`, `git status --porcelain --untracked-files=no` | Identify the running image and the checked-out FINN commit, then list tracked local edits that affect what is actually on disk. |
| `docker exec ... test -w <scratch>`, `docker exec ... df -h <scratch>` | Check whether Linux can write to the scratch directory and how much free space that filesystem has. Windows `Get-Volume -DriveLetter C,F` is the separate host-side space check. |
| `vivado -mode tcl -nojournal -nolog -notrace` via `docker exec -i` | Feed a short Tcl query to Vivado on stdin. `get_parts -quiet xczu7ev-ffvc1156-2-e` asks whether the exact FPGA part is installed. License checkout is a later synthesis check. |
| Linux `vitis_hls -version`, `perl audit-verilator.pl --version` | Check that the Linux HLS tool and the simulator launch. The Perl file points at the recovered simulator package. Its version provenance comes from the audit install record. |
| Windows `xsct.bat -eval 'puts [version]; exit'`, `aarch64-none-elf-gcc.exe --version` | Start the Vitis Tcl shell and the cross-compiler. The script sets `XILINX_VITIS` for these calls and restores it afterwards. |
| `& $launcher -Step Model -Cases 1` | Exercise an actual saved QONNX model in the recovered runtime. This is the last check, after tool discovery. |

Two useful direct checks from that work are `docker ps`, which lists running container names, and `wsl.exe --list --verbose`, which lists Windows' WSL distributions. The two lists describe different layers of the setup. [Environment record](pass_2/README.md#01-prepare-the-environment)

To see what the saved-model test calls, follow `Invoke-Replay.ps1` into `verify_export.py`. This is the direct equivalent of the `-Step Model -Cases 1` branch on this machine.

```powershell
$knownGood = '/home/thelegendiv/finn/notebooks/enet/replay_runs/known_good'
$model = 'quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in'
docker exec -e HOME=/tmp/home_dir -w $knownGood finn_persistent `
    python3 -B verify_export.py --ref "${model}_verify_ref.npz" `
    --onnx "qonnx_export=$model.onnx" --n 1
```

`--ref` supplies the stored encoded validation image and expected PyTorch class map. `--onnx` assigns a label to the graph under test, and `--n 1` limits the comparison. Linux QONNX runs the graph, and the verifier compares the resulting labels to the stored labels. The preflight got `VERIFY OK` and **99.8962%** agreement. Stage 07 separately ran PyTorch again for test 279. [Replay launcher](/F:/DEV/FINN-Replay/Invoke-Replay.ps1:29) · [Export verifier](dataflow/verify_export.py#L143)

We also saved a patch because a commit ID alone did not capture the recovered FINN build code. The underlying read is `git diff --binary HEAD -- docker/Dockerfile.finn src/finn`, issued in the container. We used Python to copy the diff bytes to `finn-build.patch` in the run folder. To repeat that capture in the new run above, use this equivalent command. `xb` creates the file only if the name is available.

```powershell
@'
from pathlib import Path
from subprocess import check_output
import sys

patch = check_output([
    'docker', 'exec', 'finn_persistent', 'git', '-C', '/home/thelegendiv/finn',
    'diff', '--binary', 'HEAD', '--', 'docker/Dockerfile.finn', 'src/finn',
])
with (Path(sys.argv[1]) / 'finn-build.patch').open('xb') as output:
    output.write(patch)
'@ | & $py -B - $newRun
```

The original patch passed `git apply --reverse --check` against the recovered checkout. This checks that the saved diff matches the currently modified files. `--check` means Git verifies applicability without changing them. Step 01 finished with the log and build patch under the active run. [Saved FINN patch](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159/finn-build.patch)

### 02 Prepare a frame and record the selected build inputs

This step runs entirely in Windows Python. We gave the preparation script the existing Pass 2 run folder and the saved audit frame. To reproduce the same check in the active run, use `$run`. To place the input bundle in the fresh run above, use `$newRun` in its place.

```powershell
$control = Join-Path $audit 'inputs\sample.raw'
& $py -B .\pass_2\prepare_inputs.py --run-dir $run --reference-frame $control
```

`--run-dir` selects where to write `inputs/`. `--reference-frame` adds a direct comparison with the old raw bytes. The script has its own saved hashes for this exact INT8 baseline and reads `workspace.json` to locate source data and settings. This wrapper's job is staging and provenance. The existing encoder in `deployment/img_intf/utils/preprocess.py` performs the conversion. [Preparation script](pass_2/prepare_inputs.py) · [Project encoder](deployment/img_intf/utils/preprocess.py)

1. **Find and check the sources.** It reads the INT8 `.pth`, per-site precision JSON, saved hardware plan, test 100 PNG, and annotation. Each file's content must match the published fingerprint for this run.
2. **Encode the image.** It opens the grayscale PNG as a 512 × 512 array. Normalization centers it around its own mean and scales it by its own standard deviation. The INT8 profile then rounds values in steps of the learned scale, clips the result, and shifts it by 128 to pack each pixel into one unsigned byte. `input_profiles.json` supplies that scale and bit width. There is one signed calculation and one unsigned byte representation of it.
3. **Check the frame.** It checks shape, data type, SHA-256, and, with the supplied reference, the bytes themselves. The new frame matched all **262,144 bytes** from the December audit.
4. **Publish the bundle.** It writes copies of the five sources, the new `.raw` frame, and the manifest in a temporary directory, then publishes them together as `inputs/`. A repeat invocation checks the existing bundle for the same contents.

We then independently opened the manifest and checked the saved file hashes with PowerShell. This is an equivalent read of the prepared directory. A hash identifies the exact file contents, even when two files have the same recognizable name.

```powershell
$inputDir = Join-Path $run 'inputs'
$manifest = Get-Content -Raw (Join-Path $inputDir 'manifest.json') | ConvertFrom-Json
$manifest.encoding
foreach ($entry in $manifest.files.PSObject.Properties) {
    $file = Join-Path $inputDir $entry.Value.file
    $hash = (Get-FileHash -LiteralPath $file).Hash
    if ($hash -ne $entry.Value.sha256) { throw "Input differs from manifest: $file" }
    "$($entry.Name) verified"
}
```

At this point `inputs` is our handoff. The next step will load the staged checkpoint and precision JSON to create a fresh QONNX bundle. The folding/FIFO plan stays available for FINN. The raw frame and annotation stay together so we can later send one and score the returned mask against the other. [Input manifest](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159/inputs/manifest.json) · [Pass 2 status](pass_2/README.md#rebuild-checklist)
