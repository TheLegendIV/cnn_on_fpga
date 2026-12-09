# How the student drove the Ours-S toolchain

The path below is the student's **512 × 512 bilinear Ours-S build at uniform INT8** for the ZCU106. Read the commands as excerpts from the original jobs and tool sessions. Each stage puts the choices that affect its result first. [Student's flow notebook](reproduce_flow.ipynb)

## 1. Prepare the data and train in PyTorch

```bash
nnUNetv2_plan_and_preprocess -d 509 --verify_dataset_integrity
nnUNetv2_train Dataset509_ARCADE_1x1_4c 2d 0 -tr nnUNetTrainerENet \
  -pretrained_weights ../data/nnUNet_results/Dataset509_ARCADE_1x1_4c/nnUNetTrainerENet_12_dense_relu__nnUNetPlans__2d/fold_0/checkpoint_best.pth
```

1. **Model and schedule.** `-tr nnUNetTrainerENet` selects the custom trainer that builds ENet and runs the PyTorch training loop. The job sets `ENET_CHANNELS=4,16,32,16,4` (how many intermediate feature maps each stage carries), `ENET_DECODER_TYPE=upsample_conv` (how the network restores resolution), and `ENET_EPOCHS=150`, `ENET_LR=1e-4` (passes over the data and size of weight updates).
2. **Starting weights.** `-pretrained_weights` takes the earlier run's best checkpoint, a saved set of learned parameters. This **warm start** trains from those weights and produces a new `checkpoint_best.pth`.
3. **Dataset and split.** `-d 509` selects the dataset for preprocessing, and `--verify_dataset_integrity` checks the image/mask pairs. For training, `2d` selects the image configuration and `0` selects fold 0, the training/validation split in `splits_final.json`. [Original training commands and settings](nas/slurm/stage_12_dense_relu_warmstart150ep.job#L76) · [Dataset files and label IDs](data/nnUNet_raw/Dataset509_ARCADE_1x1_4c/dataset.json)

### Setup and bookkeeping

The student submitted the job on Snellius with `sbatch nas/slurm/stage_12_dense_relu_warmstart150ep.job`. Slurm is the cluster scheduler. The job activates a Conda package environment with CUDA for GPU training, runs from `enet/`, and sets nnU-Net's raw, preprocessed, and results directories. `ENET_OUTPUT_FOLDER` gives the warm start its own results folder.

The student also documented a Docker model environment. This shortened invocation uses WSL paths.

```bash
docker run --rm -it --gpus all --name lightmunet_dev \
  -v /mnt/c/DEV/repos/LightM-UNet:/workspace/LightM-UNet \
  -w /workspace/LightM-UNet pytorch/pytorch:2.0.1-cuda11.7-cudnn8-devel
```

The final argument selects the PyTorch image. `--gpus all` exposes the GPU. `-v` exposes the same repo inside the container and `-w` chooses the starting directory. `-it` opens an interactive terminal, `--name` names the running container, and `--rm` removes the container after exit. Inside, `bash scripts/setup-enet.sh` installs the project dependencies and local nnU-Net fork. [Documented Docker command](reproduce_flow.ipynb#L207) · [Installer](scripts/setup-enet.sh)

## 2. Calibrate with Brevitas and fine-tune

```bash
python3 nas/post-quantization/calibrate_12_dense_relu_bilinear_upsample_256_perlayer.py \
  --model-class finn \
  --source-net-name nnUNetTrainerENet_12_dense_relu_warmstart150ep \
  --out-net-name nnUNetTrainerLayerQuantEnetFINN_12_dense_relu_warmstart150ep_bilinear_uniform_int8_calibrated \
  --dataset-name Dataset509_ARCADE_1x1_4c \
  --layer-bits-file ILP/artifacts/S12_dense_bilinear_512_uniform_v1/layer_bits_SITES_uniform_int8.json \
  --n-calibration-images 1200 --pad-to-multiple 8 --calibration-seed 0

nnUNetv2_train Dataset509_ARCADE_1x1_4c 2d 0 \
  -tr nnUNetTrainerLayerQuantEnetFINN_12_dense_relu_bilinear_upsample_256_perlayer
```

1. **What gets rounded.** `--layer-bits-file` gives Brevitas, the PyTorch quantization library, the bit width at each weight or activation site. Activations are the values passed between layers. Uniform INT8 sets these widths to eight bits. Mixed precision uses the same JSON format with different widths. [INT8 assignments](ILP/artifacts/S12_dense_bilinear_512_uniform_v1/layer_bits_SITES_uniform_int8.json)
2. **How the scale is set.** `--model-class finn` selects the PyTorch model that will be exported. The calibration script loads the run named by `--source-net-name`, passes 1,200 images from Dataset509 through it, and saves initial scales under `--out-net-name`. A **scale** is the spacing between quantized levels. [Calibration script](nas/post-quantization/calibrate_12_dense_relu_bilinear_upsample_256_perlayer.py)
3. **What gets trained.** The QAT job sets `ENET_LAYER_BITS_FILE` to that JSON, `ENET_PRETRAINED_CHECKPOINT` to the calibrated checkpoint, and `ENET_EPOCHS=15`. **Quantization-aware training (QAT)** simulates rounding during training so the weights can adapt. The new best checkpoint contains trained weights and scales. [QAT job](nas/slurm/qat_12_dense_relu_warmstart150ep_bilinear_uniform_int468_ft15ep_array.job#L105) · [Trainer inputs](enet/nnunetv2/training/nnUNetTrainer/nnUNetTrainerLayerQuantEnetFINN_12_dense_relu_bilinear_upsample_perlayer.py#L57)

```json
{
  "layer_weight_bits": {"initial.conv": 8},
  "layer_act_bits": {"initial.input_quant": 8}
}
```

### Setup and bookkeeping

The job was submitted with `sbatch --array=2 nas/slurm/qat_12_dense_relu_warmstart150ep_bilinear_uniform_int468_ft15ep_array.job`. Index 2 selects INT8 from `[4, 6, 8]`. Padding to a multiple of eight gives the model compatible dimensions. The seed fixes randomness in calibration. The checked-in job now uses a trainer alias without `_256`. The saved run used the name shown above and 512 × 512 inputs. [Recorded trainer names](reproduce_flow.ipynb#L828)

## 3. Export with Brevitas and check the graph with QONNX

```bash
python3 dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/finn_export_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep.py
```

1. **Inputs.** The exporter rebuilds the INT8 PyTorch model using the saved QAT checkpoint and the same precision JSON. `--checkpoint` and `--bits-file` can override those defaults.
2. **Graph.** `brevitas.export.export_qonnx` writes an ONNX graph with quantization operations, called **QONNX**. The `.onnx` describes the operations and connections. An adjacent `.onnx.data` stores tensor bytes when the export uses external data.
3. **Check.** The verifier gives PyTorch and QONNX the same validation inputs and compares the class picked at each pixel. `--preprocessed-dir` selects those inputs and `--n-cases` controls how many PyTorch references to generate. [Exporter and argument defaults](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/finn_export_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep.py#L79) · [Verifier](dataflow/verify_export.py#L143)

### Setup and bookkeeping

Run this from the repo root in the model environment. The build folder's `outputs/` also gets the convolution-order JSON for FINN and a reference `.npz`, a bundle of arrays for the comparison.

## 4. Set parallelism and size the buffers

```bash
python3 ILP/finn_milp.py --config config_12_dense_relu_warmstart150ep \
  --sensitivity-file ILP/artifacts/layer_sensitivity_12_dense_relu_warmstart150ep_n1200p40_seed0.json \
  --candidate-bits 8 --force-dsp --clock-mhz 100 \
  --max-lut-fraction 1.0 --max-bram-fraction 1.0 --max-dsp-fraction 1.0 --max-uram-fraction 1.0 \
  --max-fps --time-limit 900 --gap-rel 0.001 \
  --out-file ILP/artifacts/S12_512_bilin_int8_maxfps/maxfps/layer_bits_folding_maxfps.json
```

1. **Objective.** `--max-fps` searches for the highest modeled rate at 100 MHz. The student ran the solver again with `--target-fps` set to the result and `--min-resources` to find the cheaper design at that rate.
2. **Design choices.** `--config` names the architecture. `--candidate-bits 8` holds precision fixed. `--force-dsp` steers arithmetic to dedicated multiplier blocks. The fractions give the allowed shares of logic (LUTs), on-chip RAM (BRAM and URAM), and arithmetic blocks (DSPs). URAM was unused in this design. The sensitivity file describes which layers are affected by lowering precision, a choice that matters when multiple widths are allowed.
3. **Handoff.** The result is a **folding plan**, meaning how many values each layer processes in parallel. The student passed the second plan to `ILP/analytical/net_explicit.py` to size the FIFOs, the queues that buffer data between blocks. The final JSON has entries like this one. [Original solver calls](ILP/artifacts/S12_512_bilin_int8_maxfps/run_maxfps.sh) · [FIFO sizing call](reproduce_flow.ipynb#L792) · [Final plan](ILP/artifacts/S12_512_bilin_int8_maxfps/simfifo_pairs/layer_bits_folding_S12_512_bilin_int8_maxfps_pairs.json#L183)

```json
{
  "per_layer": {
    "initial.conv": {"pe": 3, "simd": 3}
  }
}
```

`pe` is the number of outputs processed together. `simd` is the number of input values handled together per output.

### Setup and bookkeeping

`--time-limit` is the solver time budget in seconds, `--gap-rel 0.001` allows a 0.1% optimization gap, and `--out-file` selects the result folder and filename.

## 5. Turn the graph into FINN partition IP

```bash
python3 -u finn_s12_preamble.py \
  quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in \
  --tag S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_pairs \
  --conv-order quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_conv_order.json \
  --folding-json layer_bits_folding_S12_512_bilin_int8_maxfps_pairs.json

python3 -u finn_s12_build.py \
  finn_deployment_outputs/S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_pairs_preamble_20261015_182343 \
  --tag S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_pairs \
  --conv-order quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_conv_order.json \
  --folding-json layer_bits_folding_S12_512_bilin_int8_maxfps_pairs.json \
  --partitions all
```

1. **Prepare the graph.** The preamble takes the ONNX basename and rewrites its operations into streaming hardware blocks. It groups them into eight **partitions** so they can be built and tested separately. The build command takes the resulting preamble directory. [Preamble launch](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/_launch_bilinear_int8_maxfps_preamble.sh)
2. **Apply the plan.** `--conv-order` connects model layer names to the hardware graph. `--folding-json` supplies the parallelism and buffer sizes. `--partitions all` compiles all eight. The student also used `--partitions 0 --probe` to compile and test a single block without assembling the whole network. [Build launch](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/_launch_bilinear_int8_maxfps_full.sh)
3. **Produce IP.** IP is a reusable circuit block that Vivado can insert into a larger design. FINN writes some blocks directly as clocked logic (**RTL**) and uses **Vitis HLS** to turn C++ into other blocks. To build the class-selection block it ran `vitis_hls hls_syn_GenericPartition_7_LabelSelect_hls_0.tcl`. Tcl is the command language used by these Xilinx tools. [Final IP and partition list](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/results/README.md)

### Setup and bookkeeping

```bash
docker exec -it -e HOME=/tmp/home_dir \
  -w /home/thelegendiv/finn/notebooks/enet finn_persistent bash
source /tools/Xilinx/Vivado/2022.2/settings64.sh
```

`docker exec` opens a shell in the running build container. `-e HOME=/tmp/home_dir` makes its installed Python packages visible. The `source` line loads the Xilinx tool settings. The student used `docker cp` to transfer scripts, the graph, and JSON files into that directory. `--tag` labels outputs and Python's `-u` streams logs as they arrive. The preamble directory above is the one used in October. A new build uses its newly produced preamble and run paths. [Student's staging layout](reproduce_flow.ipynb#L949)

## 6. Implement and export the board design in Vivado

```tcl
launch_runs impl_1 -to_step write_bitstream -jobs 12
wait_on_run impl_1
write_hw_platform -fixed -include_bit -force -file /home/thelegendiv/finn/vivado_projects/S12_512_bilin_int8/s12_512_bilin_int8/s12_512_bilin_int8_v2.xsa
```

1. **Whole-system design.** Vivado's `top.bd` is the diagram connecting the eight FINN IP blocks to clocks and DMA. **DMA** moves data between the board's memory and the accelerator.
2. **Build and hand off.** In the Vivado Tcl console, `launch_runs … -to_step write_bitstream` places the circuit, routes its wires, and writes the `.bit` that configures the FPGA. `wait_on_run` waits for it to finish. `write_hw_platform` exports the **XSA**, which describes the hardware for the processor tools. `-fixed` exports this fixed design and `-include_bit` bundles its bitstream. [October 16 Vivado journal](//wsl.localhost/FINN-Recovered/home/thelegendiv/vivado_3193492.backup.jou)

### Setup and bookkeeping

The student opened `s12_512_bilin_int8.xpr` in Vivado. A prior batch Tcl step copied the existing board project and pointed it at the rebuilt IP folders. `-jobs 12` sets build concurrency and `-force` permits replacing the XSA. The Vivado system is named `v2`. The FINN `maxfps_v1` name refers to the partition build family. [Assembly invocation](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/vivado/run_bilin_int8_vivado_project.sh)

## 7. Build the Arm programs in Windows Vitis

```tcl
platform active zcu106_s12
platform config -updatehw {C:/DEV/repos/LightM-UNet/deployment/xsa/s12_512_bilin_int8_v2.xsa}
platform generate -domains
```

```text
make all
```

1. **Match software to hardware.** In Vitis's XSCT command shell, `platform active` selects the project, `-updatehw` attaches the new XSA, and `platform generate -domains` regenerates support files for the Arm software environment. The **board support package (BSP)** provides processor-side libraries and headers, including the accelerator's device addresses.
2. **Build the two programs.** Platform generation supplies `fsbl.elf`, the first-stage bootloader that initializes the system. The app build runs `make all` in `lwip_collect_results/Debug`, calling the Arm cross-compiler to produce `lwip_collect_results.elf`. An **ELF** is an executable here. The collector accepts images from the PC and returns the FPGA's masks. [Platform commands](deployment/FINN_interface/zcu106_s12/platform.tcl#L85) · [Compiler log](deployment/FINN_interface/lwip_collect_results/Debug/lwip_collect_results_Debug.build.ui.log)

### Setup and bookkeeping

The existing platform targets Cortex-A53 core 0 in standalone mode, meaning the program runs without Linux on the board. The BSP records Ethernet settings in its generated `lwipopts.h`. [Vitis platform settings](deployment/FINN_interface/zcu106_s12/platform.spr)

## 8. Program the board and send the test images

```tcl
# Excerpt from the Vitis debugger log
connect -url tcp:127.0.0.1:3121
fpga -file C:/DEV/repos/LightM-UNet/deployment/FINN_interface/lwip_collect_results/_ide/bitstream/s12_512_bilin_int8_v2.bit
```

```powershell
.\.venv\Scripts\python.exe deployment\collect_results.py --config board_ipool
```

1. **Program before sending.** The Vitis IDE connects to the hardware server and selects the board over **JTAG**, its debug connection. `fpga -file` programs the bitstream. The remaining debugger calls use `loadhw -hw` for the matching hardware description and `dow` and `con` to download and start the bootloader and collector in turn. [Executed JTAG sequence](deployment/FINN_interface/IDE.log#L2529)
2. **Send and score.** The PC command connects to the collector over TCP at `192.168.0.111:7`. It reads held-out test PNGs and encodes them with the trained input scale from `input_profiles.json`. It stores returned masks under `deployment/img_intf/output/<model>/raw/` and compares them with the annotation PNGs for **Dice**, a measure of how much the predicted and annotated regions overlap. [Host client](deployment/collect_results.py#L258) · [Input profile](deployment/img_intf/utils/input_profiles.json)

### Setup and bookkeeping

`--config board_ipool` labels the result row in `deployment/results.csv`. The student used `--power --config board_power` for a separate run that recorded board power. Cable selection and reset commands are in the saved debugger script. [Board results](deployment/results.csv) · [Debugger script](deployment/FINN_interface/lwip_collect_results_system/_ide/scripts/debugger_lwip_collect_results-default.tcl)
