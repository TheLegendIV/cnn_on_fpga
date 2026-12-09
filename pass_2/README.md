# Pass 2 · Rebuild Ours-S INT8 from saved weights

The starting point is the trained INT8 QAT checkpoint. The end point is a new mask returned by the ZCU106 using a freshly built bitstream and firmware. This runbook records the steps we perform together. The student's toolchain guide shows the project commands and inputs behind the workflow. [Roadmap](../knowledge_transfer_roadmap.md#pass-2--build-from-saved-weights-to-a-fresh-board-mask) · [Student's toolchain](../student_toolchain.md) · [Workspace replay commands](../command_walkthrough.md#pass-2-through-the-current-stopping-point)

The active Windows run is [pass2_20261207_102318_159](/F:/DEV/FINN-Replay/runs/pass2_20261207_102318_159). The staged project source and inputs live in `F:\DEV\FINN-Replay\repo`. The Linux build workspace is `/home/thelegendiv/finn/notebooks/enet/replay_runs` inside `finn_persistent`, on the recovered WSL disk. Use a new run directory for fresh output.

## 00 Set up FINN Docker

Use these steps on a fresh x64 Windows build PC. On the recovered PC, go directly to [verify the existing container](#004-create-and-verify-the-finn-container). This setup is for the compiler used by the FINN partitions. The training container has its own instructions in [the reproduction notebook](../reproduce_flow.ipynb).

### 00.1 Install WSL 2 and Docker Desktop

1. In **Administrator PowerShell**, install Ubuntu 22.04. Restart Windows if prompted. Launch Ubuntu once and create a Linux username and password. If the distro already exists, use the verification commands below. [Microsoft WSL installation](https://learn.microsoft.com/windows/wsl/install)

   ```powershell
   wsl --install -d Ubuntu-22.04
   ```

   After the first launch, check that Ubuntu reports `VERSION 2`. [WSL command reference](https://learn.microsoft.com/windows/wsl/basic-commands)

   ```powershell
   wsl --update
   wsl --list --verbose
   ```

2. Download and run the **Docker Desktop installer for Windows x86_64**. Start Docker Desktop in Linux container mode. In **Settings → General**, use the WSL 2 based engine. In **Settings → Resources → WSL Integration**, enable `Ubuntu-22.04` and apply the change. [Docker Desktop download and installation](https://docs.docker.com/desktop/setup/install/windows-install/) · [Docker WSL 2 integration](https://docs.docker.com/desktop/features/wsl/)
3. Open an **Ubuntu Bash** terminal. Confirm Docker can start a Linux container and install Git and the CA certificates the FINN setup uses.

   ```bash
   docker version
   docker run --rm hello-world
   sudo apt update
   sudo apt install -y git ca-certificates
   ```

### 00.2 Install Vitis 2022.2 in Ubuntu

1. Download the **AMD Unified Installer 2022.2 for Linux** from AMD's release archive. The Linux self-extracting web installer is a `.bin` file. Open it from Ubuntu with WSL GUI support. The installer will prompt for an AMD account. Review the installer's disk-space estimate and allow space for the Docker image and FINN build outputs as well. [AMD 2022.2 downloads](https://www.amd.com/en/support/downloads/adaptive-socs-and-fpgas/development-tools/2022-2.html) · [Microsoft WSL GUI setup](https://learn.microsoft.com/windows/wsl/tutorials/gui-apps)

   On a new Ubuntu install, create the destination and copy the installer to the Linux filesystem. Replace the first line with the path to your actual download.

   ```bash
   installer='/mnt/c/Users/<Windows-user>/Downloads/<downloaded-installer>.bin'
   sudo install -d -o "$(id -un)" -g "$(id -gn)" /tools/Xilinx
   install -m 755 "$installer" ~/xilinx-2022.2-installer.bin
   ~/xilinx-2022.2-installer.bin
   ```

2. In the installer, select **Vitis**. Keep **Vivado** and **Vitis HLS** selected in the tool list, plus the device support for **Zynq UltraScale+ MPSoC / XCZU7EV**. Set the destination to **`/tools/Xilinx`** so the FINN container can mount it at the same path. Run the Linux library installer after installation. [AMD Vitis 2022.2 installation guide](https://docs.amd.com/r/2022.2-English/ug1393-vitis-application-acceleration/Installing-the-Vitis-Software-Platform)

   ```bash
   sudo bash /tools/Xilinx/Vitis/2022.2/scripts/installLibs.sh
   source /tools/Xilinx/Vivado/2022.2/settings64.sh
   source /tools/Xilinx/Vitis_HLS/2022.2/settings64.sh
   vivado -version
   vitis_hls -version
   vivado -mode tcl -nojournal -nolog <<'TCL'
   if {[llength [get_parts -quiet xczu7ev-ffvc1156-2-e]] != 1} {
       puts stderr {XCZU7EV device support is missing}
       exit 1
   }
   puts {Found xczu7ev-ffvc1156-2-e}
   exit 0
   TCL
   ```

3. If your installation uses a license server, run `export XILINXD_LICENSE_FILE='<port>@<license-server>'` in Ubuntu before creating the FINN container, using the port and server supplied with your license. For a local license file, set the variable to a path inside the mounted `/tools/Xilinx` tree so the container can read it. The device check above verifies installed parts. The first synthesis checks the license checkout.

The Linux compiler uses Vivado and Vitis HLS. For the later board-deployment stage, install **Vitis 2022.2 for Windows** separately so XSCT and the hardware server can use the USB JTAG cable. [AMD 2022.2 Windows installer](https://www.amd.com/en/support/downloads/adaptive-socs-and-fpgas/development-tools/2022-2.html)

### 00.3 Get the pinned FINN Docker image

The recorded `linux/amd64` image ID is `sha256:a2e6dc646dc84dae54f6e1c8bc28328c0cc425dca7a56077a42a27f9d10c03d1`. Its local tag is `xilinx/finn:v0.10.1-10-g39f0c9a6b-dirty.xrt_202220.2.14.354_22.04-amd64-xrt`. An unauthenticated Docker Hub manifest lookup for that tag returned access denied. Use an authorized registry mirror of the exact image if you have one. Otherwise, copy the image archive from the recovered PC.

**Registry mirror.** Run this in Ubuntu after signing in to the registry if required. Use the registry reference and manifest digest supplied by the image owner.

```bash
docker pull --platform linux/amd64 '<registry>/<repository>@sha256:<manifest-digest>'
```

The registry manifest digest identifies the pull. The setup checks the local image ID shown above. [Docker pull by digest](https://docs.docker.com/reference/cli/docker/image/pull/) · [Docker image IDs and digests](https://docs.docker.com/reference/cli/docker/image/ls/#list-image-digests-digests)

**Local archive.** Run the save on the recovered PC from a directory with room for the archive. Transfer the resulting tar file to the new PC. Run the load there from the directory containing the tar file. [Docker image save](https://docs.docker.com/reference/cli/docker/image/save/) · [Docker image load](https://docs.docker.com/reference/cli/docker/image/load/)

```bash
# On the recovered PC
docker image save --output finn-ours-s-2022.2.tar \
  xilinx/finn:v0.10.1-10-g39f0c9a6b-dirty.xrt_202220.2.14.354_22.04-amd64-xrt

# On the new PC
docker image load --input finn-ours-s-2022.2.tar
```

After either path, confirm the image is in the new PC's Docker store before creating the container.

```bash
docker image inspect --format '{{.Id}} {{.Os}}/{{.Architecture}}' \
  sha256:a2e6dc646dc84dae54f6e1c8bc28328c0cc425dca7a56077a42a27f9d10c03d1
```

### 00.4 Create and verify the FINN container

From Ubuntu Bash, run the setup script from the reproduction checkout. This example assumes the Windows checkout is at `C:\DEV\repos\LightM-UNet`. Change the first line if yours is elsewhere. The script fetches the pinned revisions from GitHub, restores the local FINN commits and patch, and bind-mounts the Linux Xilinx tools.

```bash
cd /mnt/c/DEV/repos/LightM-UNet
bash pass_2/finn_setup/setup.sh create finn_persistent "$HOME/finn"
bash pass_2/finn_setup/setup.sh verify finn_persistent
```

In the notebook, set `FINN_WSL_DISTRO = 'Ubuntu-22.04'`, `FINN_WSL_USER` to your Ubuntu username, `FINN_CHECKOUT` to the absolute Linux checkout path, and `FINN_REFERENCE = None` for GitHub. Set `FINN_SETUP = 'verify'` to reuse the new container. Create a second instance with a new container name and checkout. For subsequent compiler commands, provide `HOME=/tmp/home_dir` so Python can find the editable packages.

```bash
docker exec -e HOME=/tmp/home_dir finn_persistent python3 -c \
  'import finn.builder.build_dataflow_steps, qonnx, brevitas; print("FINN imports OK")'
```

#### Recovered PC commands and revision record

| What the live `finn_persistent` checkout records | Exact revision |
| --- | --- |
| FINN base from the Docker tag `v0.10.1-10-g39f0c9a6b` | `39f0c9a6b7675f62d47390fbf9a591707bcbac9b` |
| Fetched `v1.0.0-alpha` release merge | `38c42bf95abbdad493db0b0f5053060074698908`. [FINN PR #1687](https://github.com/Xilinx/finn/pull/1687) |
| Local backport of the alpha MVU RTL, with the existing wrapper interface retained | `a75d710307904607cb94b2f61a29604cb33cc6b9` |
| Local compatibility fix in `add_multi.sv` | `124b0e7119f7b46cb2c94669c1f538885e3c7c66` |
| Local backpressure fix in `finn-rtllib/mvu/mvu_vvu_axi.sv` and current FINN HEAD | `f1dba9747b746acd56ac5644ec82a62ffadf1739` |

The file `finn-rtllib/mvu/mvu_vvu_axi.sv` is byte-identical at upstream commit `7834917de570aae29948720b7e79ec9ecfc55179`, the alpha release, and the backport commit. The live file has the follow-up fix that deepens the output queue by one entry. The [incremental Git bundle](finn_setup/finn-rtl.bundle) preserves all three local commits. The [working-tree patch](finn_setup/finn-local.patch) restores four uncommitted Docker and compiler files.

In the notebook setup cell, set `FINN_SETUP = 'verify'` to check the running container. To recreate it, use `FINN_SETUP = 'create'` with a new container name and checkout. These are the equivalent PowerShell commands on this PC.

```powershell
$setup = '/mnt/c/DEV/repos/LightM-UNet/pass_2/finn_setup/setup.sh'
wsl -d FINN-Recovered -u thelegendiv --exec bash $setup verify finn_persistent
wsl -d FINN-Recovered -u thelegendiv --exec bash $setup create finn_ours_s_repro /home/thelegendiv/finn_ours_s_repro /home/thelegendiv/finn
```

The final argument to `create` supplies the recovered Git repositories. Omit it to fetch the same pinned commits from GitHub. The board build below also uses the recovered Vivado template and fixed IP from `finn_persistent`. Fresh RTL verification uses the recovered Verilator 5.48.0 wrapper described in Step 01. [Setup script](finn_setup/setup.sh)

The `finn_ours_s_repro` container created on 9 December passed verification and reproduced the saved QONNX case at **99.8962%** pixel agreement with PyTorch. Use `verify finn_ours_s_repro` to check that instance, or choose another name and path for a fresh creation.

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

## Run the six stages on this PC

The board workflow targets the **ZCU106** and the eight-partition Ours-S INT8 system. The first three stages use the existing research scripts. The Windows launcher drives the downstream stages using the recovered FINN and Vitis installations.

| Stage | Runs on | Handoff |
| --- | --- | --- |
| 1. Train Ours-S on ARCADE | CUDA training environment | FP32 checkpoint. [Training commands](../student_toolchain.md#1-prepare-the-data-and-train-in-pytorch) |
| 2. Configure and quantize | Training environment and Windows CPU replay | INT8 QAT checkpoint, QONNX with external weights, convolution order, folding and FIFO plan. The Pass 2 baseline reuses the saved INT8 checkpoint and preserved plan. [Quantization, export, and solver commands](../student_toolchain.md#2-calibrate-with-brevitas-and-fine-tune) |
| 3. Compile the dataflow IP | WSL-backed `finn_persistent` container | Eight verified FINN IP repositories under a Linux root with entries `GenericPartition_0` to `GenericPartition_7`. Keep the stitched IP and HLS child IP together. A 9 December check of the local image without mounts found the patched FINN checkout, Vivado, and Vitis HLS were absent. Package the checkout and declare the external tool mounts to reproduce this environment on another PC. [Partition build and selection](../dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/results/README.md) |
| 4. Generate the ZCU106 hardware | Vivado 2022.2 in `finn_persistent` | `design.bit`, `design.xsa`, routed reports, and a hash manifest automatically copied to Windows. |
| 5. Build and deploy the collector | Windows Vitis 2022.2 and JTAG | FSBL and collector ELF built against the exported XSA. The collector starts when XSCT runs the ELF. |
| 6. Send a test frame | Windows Python over the board Ethernet link | One returned 512 × 512 class map, its PNG, and a JSON timing and hash record. [Collector and streaming protocols](../deployment/img_intf/README.md) |

Use the same run name for every downstream command. Start from the eight FINN IP repositories selected for that run. To rehearse the downstream stages using verified IP, the December audit's assembled input is `/home/thelegendiv/finn/notebooks/enet/replay_runs/audit_20261201_163740_105/hardware/scratch/fresh-assembled`.

```powershell
$flow = '.\pass_2\Invoke-BoardFlow.ps1'
$runName = 'ours_s_int8_' + (Get-Date -Format 'yyyyMMdd_HHmmss')
$partitions = '<Linux path containing the eight GenericPartition directories>'

& $flow -Step Assemble -RunName $runName -PartitionRoot $partitions
& $flow -Step Implement -RunName $runName
& $flow -Step Firmware -RunName $runName
```

`Assemble` uses the recovered December 1 Tcl and ZCU106 base project to preserve the fixed DMA, clock, and latency monitor. `Implement` checks setup and hold slack and exports the routed reports. Staging verifies that the standalone bitstream matches the copy embedded in the XSA. If only the file transfer fails, repeat it with `-Step StageHardware`. Windows hardware outputs land in `F:/DEV/FINN-Replay/runs/<runName>/hardware`. The audited firmware builder writes its BSP, ELFs, and manifest under `runs/audit_20261201_163740_105/firmware-fresh-<runName>`. It applies the recovered lwIP send-queue settings during the build. [Launcher](Invoke-BoardFlow.ps1)

Set the ZCU106 to JTAG boot mode and power it on. Connect the JTAG USB cable, serial console, and the board Ethernet link. Start `F:/PLD/Xilinx/Vitis/2022.2/bin/hw_server.bat` in a separate terminal. Discovery should show the XCZU7 and its APU targets. Use the cable serial from that output. [AMD ZCU106 board guide, SW6 boot settings](https://docs.amd.com/api/khub/documents/FiJhhOVPF8Ijqstd8bPc6A/content#page=21)

```powershell
& $flow -Step Discover
& $flow -Step Program -RunName $runName -CableSerial '<JTAG cable serial>'
& $flow -Step Smoke -RunName $runName -BoardIp '<IP printed by the collector>'
```

`Program` checks the four firmware artifact hashes before resetting and loading the selected board. Use `-FirmwareDir` with the December audit's existing `firmware-fresh` directory to exercise the board path from the verified offline build. `Smoke` uses the prepared frame under the Windows run's `inputs` directory. Supply `-Frame` to use the frame from an earlier run. The smoke writes `board-smoke/mask.raw`, `mask.png`, and `smoke.json` in the Windows run directory. The regular test-split collector remains available for scoring and throughput measurements. [Test-split collector](../deployment/collect_results.py)
