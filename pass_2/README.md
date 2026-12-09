# Pass 2 · Rebuild Ours-S INT8 from saved weights

The starting point is the trained INT8 QAT checkpoint. The end point is a new mask returned by the ZCU106 using a freshly built bitstream and firmware. This runbook records the steps we perform together. The student's toolchain guide shows the project commands and inputs behind the workflow. [Roadmap](../knowledge_transfer_roadmap.md#pass-2--build-from-saved-weights-to-a-fresh-board-mask) · [Student's toolchain](../student_toolchain.md) · [Workspace replay commands](../command_walkthrough.md#pass-2-through-the-current-stopping-point)

The active Windows run is [pass2_20261207_102318_159](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159). The staged project source and inputs live in `F:\DEV\FINN-Replay\repo`. The Linux build workspace is `/home/thelegendiv/finn/notebooks/enet/replay_runs` inside `finn_persistent`, on the recovered WSL disk. Use a new run directory for fresh output.

## 01 Prepare the environment

Completed the local preflight on 7 December 2026 in **30.6 seconds**. The preserved QONNX graph ran in the recovered container and matched its PyTorch reference on **99.8962%** of pixels. This is the known-good control for the environment. The fresh export comes after input preparation. [Preflight log](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159/preflight.log)

| Where the step runs | Verified setup |
| --- | --- |
| Windows CPU export | Repository `.venv` with Python 3.10.4, PyTorch 2.14.0+cpu, Brevitas 0.13.4, and ONNX 1.17.0. |
| Linux compilation and simulation | Running `finn_persistent` container using image `sha256:a2e6dc646dc84dae54f6e1c8bc28328c0cc425dca7a56077a42a27f9d10c03d1`. FINN commit `f1dba9747b746acd56ac5644ec82a62ffadf1739` plus local build edits. QONNX commit `fd61cfeebbdaba351abf7e9d54cd785d7776fa4f`. |
| Linux Xilinx tools | Vivado and Vitis HLS 2022.2 under `/tools/Xilinx`. Vivado found `xczu7ev-ffvc1156-2-e`. |
| Linux RTL simulator | Use `hardware/audit-verilator.pl` in the December 1 Linux audit directory. It launches the recovered Verilator 5.48.0 package. The container's default Verilator is 4.224. |
| Windows firmware tools | Vitis XSCT 2022.2 and AArch64 GCC 11.2.0 under `F:\PLD\Xilinx\Vitis\2022.2`. |

The recovered FINN checkout has local edits as well as commits. The saved patch captures the tracked changes under `src/finn` and in `docker/Dockerfile.finn`. The audit includes the simulator package hash and exact launcher path. [FINN build patch](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159/finn-build.patch) · [Simulator restore log](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/hardware/verilator-restore.log)

Available space at preflight was **135.42 GiB on F:** and **about 30 GiB inside WSL**. The earlier full-build allowance was 18–25 GiB inside WSL. The first compilation will check current license checkout. JTAG and Ethernet are bench checks for the board step. [Scratch-space allowance](/F:/DEV/FINN-Replay/README.md)

The preflight is reusable from the repository root. `WorkspaceRoot`, `VitisRoot`, and `VerilatorWrapper` can be set for another installation. [Preflight script](Test-ReplayEnvironment.ps1)

```powershell
& .\pass_2\Test-ReplayEnvironment.ps1
```

## 02 Prepare inputs

Prepared `test_100_p0000` because the December 1 audit saved the exact encoded bytes for this held-out angiogram. The existing encoder normalizes the grayscale image, then rounds the values using the model's trained input scale, `0.027540819719433784`. It clips to the signed 8-bit range and adds 128 to store values as unsigned bytes. The image stays 512 × 512. The 262,144-byte frame matched the audit frame **byte for byte**. Preparation took **0.44 seconds** and a second run verified the same bundle. [Input encoder](/F:/DEV/FINN-Replay/repo/deployment/img_intf/utils/preprocess.py) · [Audit frame record](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/inputs/preprocessing.json)

The run's `inputs` directory holds verified copies of the files below. The manifest records each original location, SHA-256, and the frame format. The exporter will use the copied checkpoint and precision JSON. FINN will use the copied hardware plan when we build the streaming pipeline. [Input manifest](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159/inputs/manifest.json)

| File in `inputs` | What it is used for |
| --- | --- |
| `checkpoint_best.pth` | Trained weights and quantization scales for the CPU export. |
| `layer_bits_SITES_uniform_int8.json` | Weight and activation bit widths for rebuilding the quantized PyTorch model. |
| `layer_bits_folding_S12_512_bilin_int8_maxfps_pairs.json` | Preserved parallelism and buffer settings for reproducing the deployed FINN build. |
| `test_100_p0000_0000.png` | Original grayscale input. |
| `test_100_p0000_input.raw` | Encoded image to send to the accelerator. One unsigned byte per pixel, in row order. |
| `test_100_p0000.png` | Vessel annotation for scoring the returned mask. |

Replay the preparation from the repository root with the preflight's Windows Python. The script accepts an existing run directory. Repeating the command verifies an identical bundle. The optional audit file adds a direct byte comparison to the built-in hash check. [Preparation script](prepare_inputs.py)

```powershell
$root = 'F:\DEV\FINN-Replay'
$run = Join-Path $root 'runs\pass2_20261207_102318_159'
$control = Join-Path $root 'runs\audit_20261201_163740_105\inputs\sample.raw'
& .\.venv\Scripts\python.exe -B .\pass_2\prepare_inputs.py --run-dir $run --reference-frame $control
```

## Rebuild checklist

- [x] Review the three build environments and run the known-good model control.
- [x] Pin the saved checkpoint, INT8 settings, and preserved hardware plan. Encode and verify one input frame.
- [ ] Export a fresh QONNX bundle on CPU and verify it in both environments.
- [ ] Record and replay the design settings at the baseline.
- [ ] Lower the graph, build the partitions, and verify their simulated outputs.
- [ ] Assemble and implement the Vivado design. Export the bitstream and XSA.
- [ ] Generate the Vitis platform and build the startup and collector firmware.
- [ ] Run the board control and the fresh build, then save the returned mask and matching reference.
