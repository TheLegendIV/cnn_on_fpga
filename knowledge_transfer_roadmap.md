# Learn the ARCADE-to-FINN flow, one pass at a time

This guide starts from basic ML and experience using a DPU. It introduces the project-specific terms as they become useful. Open this file in VS Code's Markdown preview to see the image and diagrams. The thesis, slides, and recovered chats are optional sources in the appendices.

| Pass | What you will be able to do |
| --- | --- |
| **1. Get oriented and check the environment** | Run a saved model locally and explain how the problem, model choice, and exported graph fit together. |
| **2. Rebuild and document the full route to a mask** | Start with the saved trained weights and rebuild through the ZCU106. Record a repeatable workspace for the next person. |
| **3. Run controlled optimization experiments** | Change a resource, throughput, or accuracy choice and compare the outcome with the Pass 2 reference. |
| **4. Study the thesis contributions** | Examine the ILP formulation, resource estimation and FIFO method, and identify what the evidence supports. |

## Pass 1 · Get the environment working and learn the basic flow

### 1. Run one local check

Open PowerShell in VS Code. This check runs one saved image through the exported model in the recovered FINN container and compares the output with a saved PyTorch result.

~~~powershell
Set-Location 'F:\DEV\FINN-Replay'
.\Invoke-Replay.ps1 -Step Model
~~~

Look for `VERIFY OK`. The local check took about 11 seconds and matched the saved PyTorch label on 99.8962% of the pixels. This is a **software check**, even though it runs in the FINN environment. Dice answers a different question about how well a prediction overlaps the annotated vessels. The live board exercise starts in Pass 2. [Workspace guide](/F:/DEV/FINN-Replay/README.md)

### 2. See the task and why the model changed

An ARCADE angiogram is a grayscale image of coronary vessels. The program labels each pixel as background or one of four branches. The colors below show annotated labels on an example image. A model must predict those labels while fitting the available FPGA hardware and processing frames at a steady rate.

![ARCADE angiogram with three of the coronary branches annotated](report/sw/dataset_overlay/arcade_test_overlay_test_279_p0000.png)

The early project used **LightM-UNet**. For the later four-class task, the student used **nnU-Net v2** to train and compare models from the literature. **ENet** stood out for its size and Dice and became the baseline for the architecture experiments. The student narrowed it and changed how it sees context and restores image detail. The result was **Ours-S**, the model used for the FINN build. [Model choice and first discussion](pass_1_learning_log.md#01-angio-task-and-model-choice)

| Term | First-pass meaning | Where it mattered here |
| --- | --- | --- |
| **Ablation** | Vary one design choice and compare the results. | The student tested different channel widths, activations, context blocks, and upsampling methods. |
| **Dilation** | Leave gaps between the pixels a filter samples so it can see farther with the same number of weights. | More context can help distinguish two branches that look similar in a small crop. |
| **Bilinear upsampling** | Make a small image or feature map bigger by blending nearby values. | The decoder uses it to rebuild spatial detail. It gave a better result than the original unpooling at the selected width. |

### 3. Separate the model, its export, and the hardware

~~~text
Training completed earlier
         |
Model code + checkpoint of learned weights and scales
         |
         | export
         v
QONNX file describing the operations and quantization
   |-- run one image locally -> five scores per pixel -> label mask
   |
   `-- compile with FINN in a later pass -> streaming hardware
~~~

**Quantization** means representing numbers with fewer bits. **Brevitas** is the PyTorch library used here to describe that representation. **Quantization-aware training (QAT)** lets the model encounter the effects of rounding during fine-tuning, so it can adapt. The workspace already has the resulting checkpoint.

**ONNX** stores the network as a graph of operations and parameters. **QONNX** adds a way to express quantization in that graph. A graph optimization can combine or rearrange operations so they are easier to run. For example, an inference-time scale can sometimes be folded into the preceding convolution. We will check the output before and after a concrete change in Pass 3.

**Ready for Pass 2.** You can run the local model check, explain why the student chose and changed ENet, and point to the checkpoint, exported file, and predicted mask. For this pass, the saved artifacts let you focus on the working environment and what each file means.

## Pass 2 · Build from saved weights to a fresh board mask

Start with the saved **trained INT8 QAT checkpoint** and a source grayscale ARCADE image. The checkpoint carries forward the learned weights and scales. This is the boundary for training and QAT. This pass produces a new export, generated hardware, bitstream, firmware, and returned mask. The shipped bitstream and archived masks give us controls.

**The deliverable is the repeatable workspace.** Build in a clean run directory under the F: workspace and record the commands you actually use. Another person needs the declared inputs, exact tool versions, local machine settings, and expected results at each stage. The current snapshot is our starting point. [Pass 2 reproducibility checklist](#c-pass-2-reproducibility-checklist)

| Step | What to do in the first full rebuild | What to keep |
| --- | --- | --- |
| **1. Prepare the environment** | Check CPU Python, the recovered Linux FINN container and its patches, Xilinx 2022.2 tools and device support, and Verilator 5. Check scratch space and identify the ZCU106 bench connections. | Tool versions, source revisions, local paths, successful preflight. |
| **2. Prepare inputs** | Identify the source image, its label if scoring, the trained checkpoint, and the INT8 settings. Normalize one image and produce the exact byte input that the model and the board expect. | Image and checkpoint hashes, preprocessing parameters, encoded input, and evaluation split if used. |
| **3. Export and verify** | Export a fresh QONNX graph on CPU. Keep the weights sidecar if present. Run a reference image through PyTorch and QONNX. Repeat the check in the recovered FINN runtime before lowering the graph. | Checkpoint, graph and reference identities, graph format versions, and agreement check. |
| **4. Recreate the design settings** | Record the original folding and buffer plan, its inputs, and how the solver and FIFO tuner produced it. Replay those commands at the baseline settings and record any differences. Use the preserved plan for the thesis configuration unless the regenerated plan is verified equivalent. | Versioned plan and solver inputs, regenerated outputs, and any reproducibility gap. |
| **5. Lower and build the partitions** | Run the preparation scripts for both mappings of the first pooling operation. The deployed first partition uses the InferPool mapping. Confirm the parallelism and buffer sizes actually landed in the graph. Build and verify the first partition, p0, then build the rest and check their outputs against software reference tensors. | Graphs, applied configuration, synthesis reports, and per-partition RTL test logs. |
| **6. Make the full Vivado design** | Clone the base block design, connect fresh partitions to the board clock, reset, and data movers, then validate, implement, and route it. Export a matching bitstream and XSA. The XSA describes the hardware for the software tools. | Integration sources, required IP, routed timing and utilization, and matching bitstream and XSA hashes. |
| **7. Build board software** | In Vitis, make the platform and board support files from the fresh XSA. Build the FSBL used by the JTAG launch and the bare-metal collector firmware from source. | Platform and firmware commands, ELF files, and their matching XSA identity. |
| **8. Program, run, and capture** | Check localhost first. Use the shipped bundle as a quick board control. Load the fresh bundle over JTAG, confirm the collector address, and send the prepared image. Check the returned 512 × 512 class map with the corresponding reference. A second different image helps check that outputs update. | Input and output bytes, displayed mask, hardware and firmware hashes, actual clock, and run notes. |

**Pass 2 is complete** when a fresh build returns a board mask and its recorded recipe can be followed from a clean directory using the declared inputs. A whole-test Dice run or power run adds benchmark evidence when needed. [Local host and board steps](#4-replay-the-host-interface-and-get-masks-from-the-zcu106)

## Pass 3 · Experiment with the optimization choices

Use the Pass 2 run as the comparison point. Change one goal at a time. Start with estimates or a small build, then select which experiment merits another full run. Record what you kept fixed, what changed, and what was measured.

| Goal | First experiment |
| --- | --- |
| **Use resources differently** | Keep the quantized model fixed. Compare a larger resource budget or a different parallelism setting. Look at logic, memory and DSP use, timing, and output agreement. |
| **Increase throughput** | Identify the slowest stage, change its parallelism or buffer plan, and compare estimated cycles with synthesis and routed timing. Measure frame rate on the board for a selected full build. |
| **Compare Dice** | Use the saved trained INT4, INT6, INT8, and mixed-precision candidates. Each uses its own quantization settings and the same source images and evaluation split. Compare software accuracy first, then build a selected candidate. Fresh fine-tuning needs GPU access. |

For a new model or FPGA, carry this comparison method forward and change one side at a time. [Saved precision comparisons](report/hw/constrained_builds/dice_scores.csv) · [Verification gates](dataflow/flow_gates.py)

## Pass 4 · Understand what the thesis contributed

Once you have run a controlled experiment, inspect the choices the thesis added to the standard stack. Follow the ILP formulation that selects folding and precision under resource limits, the measured data used to calibrate resource estimates, and the analytical FIFO sizing checked against RTL and hardware. Revisit **Hessian sensitivity**, an estimate of how strongly rounding different weights or activations may affect model loss, when studying the mixed-precision experiment.

Keep the optimization problem the thesis formulated separate from the existing solver it called. Trace which claims were supported by the fixed-INT8 deployment, the controlled comparison with stock FINN, and the separate precision study. [Thesis, formulation and calibration](thesis_final_report.pdf#page=7) · [Measured and modeled cost](report/hw/constrained_builds/modelled_vs_real_cost.csv) · [Optional archive reading](#d-archive-reading-by-decision)

## Time with an AI partner

| Pass | Time to budget together |
| --- | --- |
| **1. Offline walkthrough** | **45–90 minutes** to run the check and understand the files and terms. |
| **2. Fresh rebuild and handoff** | **2–3 focused workdays** for a first documented rebuild, roughly **6–10 hours of joint hands-on work** plus build time. Budget **30–60 minutes** for the preamble and first partition checks and **6–10 hours of machine time per full build**. Overnight builds can overlap the calendar time. |
| **3. First controlled change** | **Half a day to one day** for one useful experiment through estimates and a small hardware check. Add a full build slot for each candidate we take to the board. |
| **4. Thesis contributions** | Start with **one or two sessions** on the first question you want to understand. |

The Pass 2 estimate assumes the recovered project is usable, a ZCU106 is available, and we can restore the historical simulator. If the export needs changes to lower in the older FINN environment or the Vivado project needs reconstruction, add a debugging session and possibly another build slot. I can automate file staging, commands, checks, and logging. We'll work together on the build choices and bench work. [Recovered build logs](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/results/logs/)

## How we use the project evidence

Treat the thesis and recovered chats as accounts of what the student tried. For any result we want to rely on, identify the input, artifact version, test, and measurement. Keep **reported**, **archived**, **replayed here**, and **still open** distinct.

- **Accuracy and agreement.** One local image can confirm the export behaves like its reference. The archived whole-test board Dice is about **0.7943**, stored software QAT Dice is **0.7930**, and the thesis reports **0.7946** after QAT. Retain the source of each number. [Stored accuracy](report/hw/final_results/final_results_s12_512_bilin_int8.csv) · [Thesis result](thesis_final_report.pdf#page=11)
- **Estimated and measured throughput.** The saved solver modeled **305.18 FPS at 100 MHz**. The recent rerun with the staged code modeled **190.55 FPS** at that clock. The recorded board run measured **354.8 FPS** at about **187.48 MHz**. The saved folding plan is the starting point for the shipped build. [Saved solve](ILP/artifacts/S12_512_bilin_int8_maxfps/maxfps/summary.csv) · [Board results](deployment/results.csv)
- **Scope of verification.** The original full combined simulation report predates some final partition replacements. The assembly manifest identifies the per-partition checks and the archived board evidence for the deployed version. A fresh system rebuild and live board rerun remain separate checks. [Assembly and reports](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/results/README.md)

## Reference appendices

## A. Working paths and readiness

The December 1 access check used the current Windows account. The starting point is **`C:\DEV\repos\LightM-UNet`**. Paths in the Windows table are relative to that root unless a drive letter is shown. The recovered FINN workspace and Windows Xilinx installation are available outside the student profile.

### Windows source, software, and board artifacts

| Step | Where to work and what is available |
| --- | --- |
| **Notebook, CPU reference checks, and host tests** | Run from `C:\DEV\repos\LightM-UNet` using `py -3.10`. The Python executable is `C:\DEV\Python310\python.exe`. The notebook, CPU PyTorch checkpoint replay, and protocol tests can be used here. [Reproduction notebook](reproduce_flow.ipynb) · [Host protocol code](deployment/img_intf/) |
| **Dataset509 replay** | Use `data\nnUNet_raw\Dataset509_ARCADE_1x1_4c` for `imagesTs`, `labelsTs`, and the saved `splits_final.json`. All 300 test pairs are present. [Prepared test dataset](data/nnUNet_raw/Dataset509_ARCADE_1x1_4c/) |
| **Original ARCADE data** | Read `F:\Users\320303490\Downloads\archive\data\syntax`. The `train`, `val`, and `test` subdirectories each contain `images` and `annotations\<split>.json`. All 1,000 / 200 / 300 referenced PNG headers were readable. Three sampled source test frames matched the prepared grayscale pixels. The notebook's `archive\dataset-prep\prepare_arcade_multiclass.py` remains unlocated. [Recovered raw data](</F:/Users/320303490/Downloads/archive/data/syntax>) · [Notebook preparation recipe](reproduce_flow.ipynb) |
| **FP32 training and Brevitas QAT** | Use `enet\` and `nas\slurm\`. The existing `data\nnUNet_preprocessed\Dataset509_ARCADE_1x1_4c\nnUNetPlans_2d` covers all 1,200 training and validation IDs. Stage the recorded split from the raw tree into the preprocessed tree of the training checkout as in notebook §3.5. The preprocessed bundle is local to this machine. The notebook expects a CUDA container with the repo at `/workspace/LightM-UNet`. The original Snellius jobs use `$HOME/LightM-UNet`. This PC exposes Intel graphics and CPU PyTorch, and the training container is absent. [nnU-Net code](enet/) · [Preprocessed training data](data/nnUNet_preprocessed/Dataset509_ARCADE_1x1_4c/) · [Training and QAT jobs](nas/slurm/) |
| **Saved model inputs** | Use the original `checkpoint_best.pth` files below. The INT8 checkpoint uses the historical trainer name with `upsample_256`, and the final inference data is 512 × 512. The calibration seed checkpoint for a new QAT job can be regenerated from continued FP32. [Continued FP32 checkpoint][fp32-checkpoint] · [INT8 QAT checkpoint][int8-checkpoint] |
| **Cost model, ILP, and FIFO plan** | Work from the repo root with `ILP\`, `ILP\artifacts\S12_512_bilin_int8_maxfps`, and `report\hw\constrained_builds`. The saved `maxfps`, `pinned_minres`, and `simfifo_pairs` outputs are present. Windows Python can load PuLP and finds CBC. A fresh solve should use a separate work directory for scratch files. [ILP artifacts](ILP/artifacts/S12_512_bilin_int8_maxfps/) · [Calibration reports](report/hw/constrained_builds/) |
| **QONNX export** | Run the export from the model environment and look in `dataflow\builds\S12_dense_512_bilinear_int8_maxfps_v1\outputs` for the graph, convolution order, and saved references. The repo's ONNX and reference NPZ match the recovered container copies by hash. [Export bundle](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/outputs/) |
| **ZCU106 programming** | Open `deployment\FINN_interface` in Vitis. Windows XSCT is at `F:\PLD\Xilinx\Vitis\2022.2\bin\xsct.bat`. The bitstream in the Vitis workspace matches the bitstream embedded in the v2 XSA. Adjust the saved JTAG launch to the attached board. Its SD-card image contains the later v3 bitstream. Use the v2 JTAG bundle for the `board_ipool` replay. [v2 bitstream](deployment/FINN_interface/zcu106_s12/hw/s12_512_bilin_int8_v2.bit) · [v2 XSA](deployment/xsa/s12_512_bilin_int8_v2.xsa) · [FSBL](deployment/FINN_interface/zcu106_s12/export/zcu106_s12/sw/zcu106_s12/boot/fsbl.elf) · [Collector ELF](deployment/FINN_interface/lwip_collect_results/Debug/lwip_collect_results.elf) · [JTAG launch sequence](deployment/FINN_interface/lwip_collect_results_system/_ide/scripts/debugger_lwip_collect_results-default.tcl) |
| **Board results and investigation** | The existing 300 masks under `deployment\img_intf\output\s12_512_bilinear_int8_maxfps\raw` were rescored offline at **0.7942668 Dice**, matching the recorded row. Run the collector from the repo root with a fresh name. It stores outputs under `deployment\img_intf\output\<run>\raw` and upserts the results CSV. A new measurement needs the live ZCU106 and a verified Ethernet connection. [Archived board masks](deployment/img_intf/output/s12_512_bilinear_int8_maxfps/raw/) · [Collector](deployment/collect_results.py) · [Board results](deployment/results.csv) · [Power results](deployment/power_results.csv) · [Final report tables](report/hw/final_results/) |

### Recovered WSL, Docker, and Vivado

Browse the live workspace from Windows at `\\wsl.localhost\FINN-Recovered\home\thelegendiv\finn`. In WSL and in the running `finn_persistent` container it is `/home/thelegendiv/finn`. The Docker work directory and Linux Xilinx tools are persistent bind mounts. The WSL disk backing this workspace is `F:\FINN-Recovered\ext4.vhdx`. Docker Desktop's active image store is `F:\Docker-Desktop-320323569\DockerDesktopWSL\disk\docker_data.vhdx`. The original `F:\DEV\DockerDesktop\Data\ext4.vhdx` and `F:\finn_backups` are recovery sources. Work through the live filesystem and container for the investigation.

| Step | Validated Linux working path |
| --- | --- |
| **FINN, QONNX, and golden RTL** | Run in `finn_persistent` with `HOME=/tmp/home_dir` and working directory `/home/thelegendiv/finn/notebooks/enet`. This contains `verify_export.py`, the exported model and reference, `golden_per_partition.py`, and the saved `golden_pp_int8/summary.json`. All eight assembled partition paths resolve under `finn_build_tmp/S12_dense_512_bilinear_int8_maxfps_v1_assembled`. |
| **Fresh FINN build** | From the same working directory, the original inputs are under `finn_deployment_outputs/S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_pairs_preamble_20261015_182343`. The patched checkout is `/home/thelegendiv/finn`. Source the settings in `/tools/Xilinx/Vivado/2022.2` and `/tools/Xilinx/Vitis_HLS/2022.2`. Give a new build separate `--build-dir` and `--output-dir` paths. Check WSL free space before copying or launching a full build. [Build entry point](dataflow/finn_s12_build.py) |
| **Vivado system assembly** | The assembly base is `/home/thelegendiv/finn/vivado_projects/S12_512_bilin_mixed68/s12_512_bilin_mixed68/s12_512_bilin_mixed68.xpr`. The preserved thesis-era INT8 project is `/home/thelegendiv/finn/vivado_projects/S12_512_bilin_int8/_backup_pre_v2_20261017/s12_512_bilin_int8.xpr`. All 81 declared IP repository paths resolve. Use a fresh project copy for implementation. The recovered v2 XSA matches the repo copy. The current mutable project's implementation report belongs to v3. The exact v2 integrated utilization report is still unlocated. [Assembly scripts](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/vivado/) |
| **Historical sessions** | VS Code transcripts and repo notes are under `F:\Users\320303490\AppData\Roaming\Code\User\workspaceStorage\7ace68f03b41eea2da3ecb43714c836d\GitHub.copilot-chat`. Copilot CLI sessions are under `F:\Users\320303490\.copilot\session-state`. Appendix D links to the relevant files and lines. [Recovered environment note][container] |

**Pass 1 is ready:** the CPU environment, recovered Docker tools, and saved model can run locally. Pass 2 needs the bench ZCU106 and Verilator 5.48.0 for fresh RTL compilation. CUDA is needed to repeat training or QAT. Raw regeneration still needs the original four-class conversion script. The exact v2 utilization report remains unlocated.

## B. Replay commands

Use the commands here when you reach the corresponding pass. The F: launcher handles the first offline check. The notebook's `ours-s` reuse settings explain where the preserved artifacts came from. Use a distinct run name when collecting new results. [Reproduction notebook](reproduce_flow.ipynb) · [Repository conventions](AGENTS.md)

### 1. Confirm the software inputs

Locate Dataset509's 300 held-out 512 × 512 test images and masks, the continued FP32 checkpoint, and the INT8 QAT checkpoint in notebook §1.2. Run the CPU model check in §3.4 and verify **24,261 parameters**. Open a test frame and its mask side by side. The mask uses 0 for background and 1–4 for LAD, RCA, LCX, and LM. [Dataset manifest](data/nnUNet_raw/Dataset509_ARCADE_1x1_4c/dataset.json) · [Reproduction notebook](reproduce_flow.ipynb)

### 2. Run one real QONNX inference

Use the recovered `finn_persistent` container, which was running when checked on December 1. Its editable FINN/QONNX/Brevitas toolchain uses `HOME=/tmp/home_dir`, and its Vivado and Vitis HLS executables are version 2022.2. Run from PowerShell. [Repository environment](AGENTS.md) · [Recovered container notes][container]

```powershell
$work = '/home/thelegendiv/finn/notebooks/enet'
$export = 'quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in'
docker exec -e HOME=/tmp/home_dir -w $work finn_persistent python3 -B verify_export.py `
    --ref "$($export)_verify_ref.npz" --onnx "qonnx_export=$export.onnx" --n 1
```

Accept `VERIFY OK`. This check ran successfully in the recovered container in about 20 seconds, with **99.8962% pixel agreement** to the saved PyTorch mask for `val_5_p0000`. This is a fixed validation reference for checking the export. Use the 300 test frames for the published benchmark. [Verification script](dataflow/verify_export.py) · [QONNX and reference bundle](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/outputs/)

### 3. Run one partition in RTL

Start with the recorded p0 result in `golden_pp_int8/summary.json`. To replay the same case, copy the recovered initial-pool partition and reuse its cached testbench. The recovered cache keys matched during the read-only check. The copy preserves timestamps used by the cache key and gives the harness its own report directory. A cache miss requires a working Verilator 5 executable. The archived compile script points to a missing Verilator 5 path, and the current PATH resolves Verilator 4.224. [Golden harness](dataflow/golden_per_partition.py) · [Cache behavior](dataflow/rtlsim_golden.py) · [Final partition manifest](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/results/README.md)

```powershell
$work = '/home/thelegendiv/finn/notebooks/enet'
$export = 'quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in'
$preamble = 'finn_deployment_outputs/S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_pairs_preamble_20261015_182343'
$source = 'finn_build_tmp/S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_ipool_p0/GenericPartition_0'
$run = 'finn_build_tmp/replay_p0_' + (Get-Date -Format yyyyMMdd_HHmmss)
docker exec -w $work finn_persistent mkdir $run
if ($LASTEXITCODE -ne 0) { throw 'Could not create RTL work directory.' }
docker exec -w $work finn_persistent cp -a $source "$run/GenericPartition_0"
if ($LASTEXITCODE -ne 0) { throw 'Could not copy the recovered p0 partition.' }
docker exec -e HOME=/tmp/home_dir -w $work finn_persistent python3 -B golden_per_partition.py `
    --preamble $preamble --build-tmp $run --ref "$($export)_verify_ref.npz" `
    --cases 0 --partitions 0 --jobs 1 --out "$run/golden"
```

Check the output count and agreement to the software boundary tensor. The saved final results record bit-exact agreement on all eight partitions for both reference cases. The shipped design combines p0 from the InferPool rebuild, p1/p5/p7 from the corrected FIFO rebuild, and p2/p3/p4/p6 from the original pair-tuned build. The retained combined RTL report predates those swaps. Use the final per-partition golden checks and board run as the evidence for the shipped assembly. [Oct 16 assembly and RTL checkpoint][final-rtl] · [Final partition manifest](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/results/README.md)

### 4. Replay the host interface and get masks from the ZCU106

This is a Pass 2 exercise. Start with the host-only loopback using `Invoke-Replay.ps1 -Step Host`, or the direct command below. The separate host check passed all 29 tests. An earlier Windows run failed a paced-send timing assertion. If it recurs, investigate the host timing separately from the model check. [Protocol guide](deployment/img_intf/README.md)

```powershell
py -3.10 -B -m unittest deployment.img_intf.test.test_collect_protocol deployment.img_intf.test.test_stream_loopback
```

On the bench, load the shipped **`s12_512_bilin_int8_v2` bitstream/XSA** and **`lwip_collect_results.elf`** with Vitis 2022.2. The tracked launch script shows the platform, FSBL, and ELF load order. Check its local Xilinx path and JTAG target against the attached board, then confirm the collector firmware's address in the serial console. The separate `lwip_stream` app and `stream_images.py` reproduce the live overlay in slide 17. Start with the collector for a reproducible mask and timing capture. [Measured XSA](deployment/xsa/s12_512_bilin_int8_v2.xsa) · [Vitis launch sequence](deployment/FINN_interface/lwip_collect_results_system/_ide/scripts/debugger_lwip_collect_results-default.tcl) · [Protocol guide](deployment/img_intf/README.md)

From the repository root, set `$board` to the address shown by the collector firmware. The original default was `192.168.0.111`. This command makes a new run directory and adds a new results row. Open one returned mask alongside its input and verify the output contains 512 × 512 class IDs. [Collector](deployment/collect_results.py) · [Input quantization profiles](deployment/img_intf/utils/input_profiles.json)

```powershell
$board = '192.168.0.111'  # Replace with the address confirmed on the bench.
$run = 'replay_s12_' + (Get-Date -Format yyyyMMdd_HHmmss)
py -3.10 -B deployment/collect_results.py --ip $board --model-name $run `
    --input-profile s12_512_bilinear_int8_maxfps --config replay_smoke `
    --limit 10 --repeats 1 --latency-warmup 0 --latency-images 2 --latency-repeats 1
```

For an exact same-input comparison on the board, the IMGC client can replay `u[0]` from the saved NPZ as one raw frame and compare its output with `pred[0]`. The collector smoke above uses the first ten test PNGs. [IMGC client](deployment/img_intf/interfaces/collect_split.py)

Once the smoke passes, run the same collector with a new run name and `--config replay_test_split`. Omit the smoke-only limit, repeat, and latency options to use the 300-image split and default timing settings. Add `--power` after verifying the timing run. Compare your board capture with `board_ipool` and record the clock, bitstream and ELF hashes, and the output masks. [Oct 16 timing checkpoint][timing] · [Oct 22 power run][power] · [Board results](deployment/results.csv) · [Power results](deployment/power_results.csv)

| Measurement | Recorded reference |
| --- | --- |
| Dice on 300 test images | 0.7943 on the board. The stored software checkpoint evaluation is 0.7930 and the thesis reports 0.7946. Retain each source's value in your log. |
| Stream throughput at 187.48 MHz | 354.8 FPS over the full run, 356.5 FPS after accounting for the pipeline fill. |
| Single-image latency | 6.872 ms from first input beat to last output beat. |
| Energy across 18 monitored rails | 16.1 mJ per image total, 5.2 mJ per image above idle. |

**Current replay status.** The CPU model check, one live PyTorch checkpoint inference, one live QONNX inference, and both localhost protocol suites passed. On the same saved input, the reloaded PyTorch model produced a 512 × 512 mask with 99.8943% agreement to the saved mask. The RTL command and board loading sequence are staged for the next hands-on session. [CPU and board checks](reproduce_flow.ipynb) · [Stored accuracy results](report/hw/final_results/final_results_s12_512_bilin_int8.csv)

## C. Pass 2 reproducibility checklist

### Dependencies to declare

| Layer | Known environment and what must be recorded |
| --- | --- |
| **CPU export and host tools** | Windows Python **3.10.4**, PyTorch **2.14.0 CPU**, Brevitas **0.13.4**, ONNX **1.17.0**, QONNX **1.0.0**, ONNX Runtime **1.23.2**, onnxoptimizer **0.4.2**, onnxscript **0.7.2**, protobuf **7.36.2**, PuLP **3.3.2** with CBC, NumPy **2.2.6**, Pillow **12.3.0**, and SciPy **1.15.3** are the staged environment. Capture the working lockfile and creation command. The first export from that environment passed its numerical gate. |
| **FINN compiler** | Recovered Linux Docker image ID beginning `a2e6dc646dc8`, patched FINN checkout `f1dba9747` plus local changes, QONNX `fd61cfe`, Brevitas `84f42259`, PyVerilator `ce0a08c`, and finn-hlslib `16e5847`. Its Python is **3.10.12** with ONNX **1.17.0** and ONNX Runtime **1.18.1**. Capture the image, tool source revisions, patches, and how the container sets `HOME=/tmp/home_dir`. Keep the export and compiler environments as separate entries. |
| **FPGA build and simulation** | Linux **Vivado 2022.2** and **Vitis HLS 2022.2**, device support for `xczu7ev-ffvc1156-2-e`, the applicable build license, and the tool settings for the shell. Historical RTL used the **Verilator 5.48.0** Linux wheel with a C++17 compiler and make. The recovered PATH has 4.224. Restore and verify 5.48.0 before a fresh RTL compile. |
| **Vivado board shell** | Capture the mixed68 base project and block design sources, clock/reset/DMA settings, the latency monitor IP, and the referenced DMA IP from the earlier project. Capture or regenerate every fixed IP dependency in the portable workspace. Record the base project and Tcl revisions. The current F: snapshot refers to those assets in recovered WSL. |
| **Firmware and bench** | Windows **Vitis 2022.2 / XSCT** with the matching board platform and AArch64 application toolchain, the ZCU106, JTAG hardware access, serial console, and an Ethernet connection to the collector. Set the cable and network address in local configuration. Record the actual clock used to convert runtime ticks to seconds. |

### How to turn the current snapshot into a handoff

1. **Declare the starting files.** Hash the saved trained checkpoint, raw example image, labels for scoring, precision file, saved folding/FIFO plan, calibration inputs the scripts consume, and shell sources. Use the staged test PNGs for replay. Recreating the complete training dataset from the original annotation export is its own preparation job and the exact conversion script remains unlocated.
2. **Capture executable stage commands.** Record the real arguments for preprocessing, CPU export and verification, the optimizer and FIFO tuning, both FINN preambles and the folding/FIFO landing checks, partition code generation and golden RTL, Vivado validation/implementation/bitstream/XSA export, Vitis platform/FSBL/application build, and the JTAG/collector steps. Place the new run outputs in timestamped folders. Include a way to resume after each successful stage.
3. **Preserve the deployed assembly.** The original run uses InferPool p0, corrected p1/p5/p7, and p2/p3/p4/p6 from the pair-tuned build. The staged plan predates an explicit pool-implementation field, so the InferPool preamble used its documented route setting. Check the landed graph and validate the assembled outputs. The base-project Tcl prints step status, so check the validation and generation return codes and the resulting IP reports. [Original launch and assembly files](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/) · [Assembly manifest](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/results/README.md)
4. **Give the next person a bootstrap and configuration.** Keep pinned dependency instructions, source revisions and patches, machine-specific paths, reusable command files, artifact hashes, and the expected and fresh result records together. Record where to install the licensed tools and set local paths. Make Windows Python, the FINN container and mounts, IP paths, and cable/IP settings configurable. [Platform build reference](deployment/FINN_interface/zcu106_s12/platform.tcl)
5. **Validate the handoff.** Follow the recorded entry points in a clean run folder, review the output after each stage, and use the fresh bundle for a live mask. Keep observed agreement, tool versions, timings, report paths, and any reproducibility gaps in the run log.

**Verified so far.** The fresh CPU export passed inference verification in the recovered FINN environment at **99.9424% pixel agreement** with its one-case PyTorch reference. This verifies software execution of the **IR 10/opset 20** graph there. The shipped graph uses **IR 7/opset 14**. [Fresh export preflight log](/F:/DEV/FINN-Replay/runs/pass2_export_preflight_20261201_154712_624.log)

The December 1 offline audit restored the historical simulator and rebuilt the FINN partitions, Vivado design, and Vitis firmware. Pass 2 records the repeatable steps in a clean run directory and checks the resulting build on the board. The preserved solver plan is the starting control for the hardware build. [Offline audit](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/AUDIT.md) · [Pass 2 runbook](pass_2/README.md) · [FINN build entry point](dataflow/finn_s12_build.py)

## D. Archive reading by decision

Follow these excerpts after the associated hands-on stop or when a later pass raises the question. The local JSONL links open at specific lines on the recovery PC. Some October threads duplicate their earlier history.

The original documents are here for source checks. [Latest thesis][latest-thesis] · [Defense slides][defense]

- **Where the model came from.** The May 28 LightM-UNet training commit (`89ee23efeb`) and July 22 Dataset501 study (`68b46c351c`) trace the early work. Read the corrected-width August synthesis and the September decoder rewrite for how the hardware path evolved. [Early research log](nas/foundation_log.md) · [Aug 17 ENet synthesis][early-enet] · [Sep 14 decoder rewrite][bilinear]
- **Getting the graph and numbers right.** Read the first lowering, the calibration and checkpoint trials, then the activation-scale bug and the decision to verify each handoff. [Jul 28 lowering][first-finn] · [Sep 8 calibration][calibration] · [Sep 14 checkpoint][checkpoint] · [Oct 8 scale bug][scales] · [Oct 9 golden verification plan][golden-plan]
- **Making the build fit and run.** Read the estimation mismatch, cost-model refit, FIFO role matching, and final RTL assembly. [Sep 15 synthesis gap][ooc-gap] · [Oct 18 recalibration][refit] · [FIFO mapping note][fifo-bridge] · [RTL stall note][mvu] · [Oct 16 assembly checkpoint][final-rtl] · [Nov 1 stock FIFO comparison][fifo-comparison]
- **Interpreting the measured results.** Read the board timing and power captures first. The constrained precision sweep and the DPU flow answer separate research questions. [Oct 16 timing][timing] · [Oct 22 power run][power] · [Oct 29 constrained builds][ablation] · [DPU QAT checkpoint][dpu]

[latest-thesis]: </C:/Users/320323569/Downloads/final_thesis_1316931.pdf>
[defense]: </C:/Users/320323569/Downloads/A_Resource_Aware_ILP_Solver_for_Low_Power_Streaming_CNNs_on_FPGA.pptx>
[fp32-checkpoint]: <data/nnUNet_results/Dataset509_ARCADE_1x1_4c/nnUNetTrainerENet_12_dense_relu_warmstart150ep__nnUNetPlans__2d/fold_0/checkpoint_best.pth>
[int8-checkpoint]: <data/nnUNet_results/Dataset509_ARCADE_1x1_4c/nnUNetTrainerLayerQuantEnetFINN_12_dense_relu_bilinear_upsample_256_perlayer_12_dense_relu_warmstart150ep_bilinear_uniform_int8_perlayer_ft15ep__nnUNetPlans__2d/fold_0/checkpoint_best.pth>
[container]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/memory-tool/memories/repo/finn-container-env.md>
[early-enet]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/transcripts/2f02bc4f-cf2b-4b3e-adba-d8f2484b91d6.jsonl:14809>
[bilinear]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/transcripts/03f35851-f631-48ca-afa9-dabb6d82dbf5.jsonl:4269>
[ooc-gap]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/transcripts/03f35851-f631-48ca-afa9-dabb6d82dbf5.jsonl:6814>
[refit]: </F:/Users/320303490/.copilot/session-state/9f79d119-98e4-4321-b247-be4d4f621875/events.jsonl:14884>
[calibration]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/transcripts/7d2d64f2-e37c-4946-9ba4-fd6a0472f980.jsonl:2338>
[checkpoint]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/transcripts/03f35851-f631-48ca-afa9-dabb6d82dbf5.jsonl:4684>
[scales]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/memory-tool/memories/repo/finn_act_scale_loading_bug.md:3>
[golden-plan]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/chatSessions/30a410e6-ec4d-4cd9-b402-a2622d049070.jsonl:598>
[final-rtl]: </F:/Users/320303490/.copilot/session-state/9f79d119-98e4-4321-b247-be4d4f621875/events.jsonl:4768>
[fifo-bridge]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/memory-tool/memories/repo/finn_s12_fifo_bridge.md:59>
[mvu]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/memory-tool/memories/repo/mvu_rtl_stall_bug.md:8>
[timing]: </F:/Users/320303490/.copilot/session-state/9f79d119-98e4-4321-b247-be4d4f621875/events.jsonl:9810>
[power]: </F:/Users/320303490/.copilot/session-state/9f79d119-98e4-4321-b247-be4d4f621875/events.jsonl:18301>
[fifo-comparison]: </F:/Users/320303490/.copilot/session-state/9f79d119-98e4-4321-b247-be4d4f621875/events.jsonl:22165>
[first-finn]: </F:/Users/320303490/AppData/Roaming/Code/User/workspaceStorage/7ace68f03b41eea2da3ecb43714c836d/GitHub.copilot-chat/transcripts/2f02bc4f-cf2b-4b3e-adba-d8f2484b91d6.jsonl:1590>
[ablation]: </F:/Users/320303490/.copilot/session-state/9f79d119-98e4-4321-b247-be4d4f621875/events.jsonl:19783>
[dpu]: </F:/Users/320303490/.copilot/session-state/59d186c9-ebf1-4e0f-97d1-1d73aeefaa03/events.jsonl:5755>
