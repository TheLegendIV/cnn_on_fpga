# Pass 1 learning log

Use the stage numbers in the checklist to find the discussion, examples, and remaining questions. Add an entry when we open a stage and keep your own explanation or a worked example when we close it. The offline audit gives us known working artifacts and measured results to consult. [Checklist](pass_1_checklist.md) · [Student's toolchain](student_toolchain.md) · [Replay commands](command_walkthrough.md#pass-1-commands) · [Offline audit](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/AUDIT.md)

## 01 Angio task and model choice

Opened **2 December 2026**. The first discussion starts with the input, the expected output, and the model choice.

### One image and its mask

The input is one **512 × 512 grayscale coronary angiogram**. The model scores five labels at each pixel. Taking the highest-scoring label gives a **512 × 512 mask** with one integer per pixel. The labels are **0 background, 1 LAD, 2 RCA, 3 LCX, and 4 left main**. The colored overlay below shows where the annotated labels sit on one source image. [Source image](/F:/DEV/FINN-Replay/repo/data/nnUNet_raw/Dataset509_ARCADE_1x1_4c/imagesTs/test_279_p0000_0000.png) · [Reference mask](/F:/DEV/FINN-Replay/repo/data/nnUNet_raw/Dataset509_ARCADE_1x1_4c/labelsTs/test_279_p0000.png)

![Grayscale coronary angiogram with its annotated vessel branches overlaid in color](report/sw/dataset_overlay/arcade_test_overlay_test_279_p0000.png)

### Why ENet became the starting point

**LightM-UNet was the early prototype.** The May 28 commit `89ee23efeb` records LightM-UNet training on ARCADE. The July 22 commit `68b46c351c` records a study of ENet and a narrower ENet variant on a binary vessel task. The thesis benchmark used the later four-class task, where LightM-UNet was one of the comparison models. [Project history](knowledge_transfer_roadmap.md#d-archive-reading-by-decision) · [Dataset transition](nas/README.md)

**Original ENet became the baseline for redesign.** The student trained and compared existing models from the literature on the same four-class task using **nnU-Net v2**. The design goals were good Dice, low compute and storage costs, and operations that could be mapped to a streaming FPGA. ENet had the highest Dice among the prior models under five billion FLOPs per image and the fewest learned parameters among the prior models in the table. The student then specified variants to test in stages and automated their training and scoring with Slurm. That part was a structured architecture search. [Thesis §IV-A and Table IV](/C:/Users/320323569/Downloads/final_thesis_1316931.pdf) · [Sweep workflow](nas/README.md) · [Verified benchmark rows](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/claims/audit-completeness/benchmark_selection_and_background_baseline.json)

| Model | Learned parameters | Compute per image | Four-class test Dice |
| --- | ---: | ---: | ---: |
| LightM-UNet | 1.34 million | 4.70 billion FLOPs | 0.7239 |
| Original ENet | 369,692 | 4.25 billion FLOPs | 0.8091 |
| Ours-S | 24,261 | 0.297 billion FLOPs | 0.7876 |

Dice measures overlap with the annotated mask. In this comparison, Ours-S used about **one fifteenth as many parameters** and **one fourteenth as many operations** as the original ENet, with Dice about **2.2 percentage points lower**. That is the trade-off behind the architecture we are following. [Recomputed architecture counts](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/claims/audit-completeness/completeness.json)

### Why the student narrowed ENet

The student chose quarter-width **Ours-S** to leave resource headroom at the target throughput on the ZCU106. At INT8 and a 150 FPS target, the thesis estimated that **half width in the optimized model family** would use about 90% of the logic and 75% of the block RAM. The quarter-width estimates were about 64% and 33%. Those are resource-model estimates, the evidence the thesis uses to explain the width decision. [Thesis §V-A](/C:/Users/320323569/Downloads/final_thesis_1316931.pdf) · [Width comparison and settings](report/hw/width/README.md)

### What defines Ours-S

- **A narrow encoder and decoder.** The encoder reduces the spatial grid and the decoder restores it. Fewer channels mean fewer feature values at each position. A FIFO is a queue between streaming stages. If a link carries four channels per position instead of sixteen, it still connects the same two stages and carries fewer values. The queue's physical width and depth depend on how FINN packs the values and how the stages run.
- **A redesigned context section.** Original ENet already used some dilated filters alongside regular and asymmetric ones. Ours-S used a repeating pattern of dilated filters in the middle. Sampling farther apart lets a small filter use a wider neighborhood.
- **Bilinear upsampling and ReLU.** Original ENet's max-unpool decoder used positions saved by the encoder. The redesigned decoder blends neighboring values to enlarge a feature map. ReLU keeps positive values and maps negative values to zero. [Model configuration](ILP/configs/config_12_dense_relu_warmstart150ep.py) · [Architecture experiments](report/sw/ablation.csv)

An **ablation** is a comparison that varies one design choice to see what it contributes. The student tested width, context blocks, decoder upsampling, and activation choices. For example, the quarter-width decoder comparison used bilinear upsampling, nearest-neighbor upsampling, and max-unpooling and measured how Dice changed. The chosen design combines the changes that came out of those experiments. [Decoder and context comparisons](report/sw/ablation.csv)

### Discussion record

**Your explanation or example** — You traced the early LightM-UNet work to the literature-informed choice of ENet, then to making ENet smaller while preserving useful Dice. You identified channel width, dilation, and bilinear upsampling as the design choices to understand.

**Questions and clarifications** — We checked what the thesis demonstrates about FPGA fit, how fewer channels affect the data carried by a FIFO, and what makes a comparison an ablation. The thesis uses “we” to describe the student's work.

**Completion** — Checked off on 2 December 2026 after the model-choice discussion. [Stage 01 in the checklist](pass_1_checklist.md#01-angio-task-and-model-choice)

## 02 Train the floating-point model

Opened **2 December 2026**. Follow how the Ours-S architecture from Stage 01 gets the learned weights we will use for inference.

### What the student trained on

Each training example pairs a grayscale angiogram with a reference mask. A pixel with label 2 in the mask is a target for the RCA class at the same image position. In the recorded Dataset509 split, **1,000 training images** supply examples for updating weights and **200 validation images** help the trainer choose which weights to save. The **300 test images** are used to evaluate a saved model. [Training and validation split](data/nnUNet_raw/Dataset509_ARCADE_1x1_4c/splits_final.json) · [Verified split counts](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/claims/audit-completeness/completeness.json)

### One training step

The trainer sends a batch of images through the model. For each pixel, the model produces five scores. The trainer compares the scores with the labels in the masks to compute a **loss**, a number the training step tries to lower. This job uses cross-entropy, which penalizes giving the correct pixel label low probability, and Dice loss, which rewards overlap with the vessel masks. The optimizer then updates the weights so that future predictions can improve. [Trainer loss](enet/nnunetv2/training/nnUNetTrainer/nnUNetTrainer.py#L350)

### Which checkpoint carried forward

The student's final floating-point run started from an earlier trained Ours-S checkpoint. This is a **warm start**. The job trained the same architecture on a new 150-epoch schedule with a lower learning rate, the setting that controls the size of weight updates. During validation, the trainer used a smoothed estimate of vessel-class Dice to decide when to save a new `checkpoint_best.pth`. That file stores the learned weights along with training state. It supplies the weights for the floating-point replay and the later quantization work. [Training job](nas/slurm/stage_12_dense_relu_warmstart150ep.job) · [Training log](data/nnUNet_results/Dataset509_ARCADE_1x1_4c/nnUNetTrainerENet_12_dense_relu_warmstart150ep__nnUNetPlans__2d/fold_0/training_log_2026_9_6_19_55_17.txt) · [Saved FP32 checkpoint](/F:/DEV/FINN-Replay/repo/data/nnUNet_results/Dataset509_ARCADE_1x1_4c/nnUNetTrainerENet_12_dense_relu_warmstart150ep__nnUNetPlans__2d/fold_0/checkpoint_best.pth)

### What the checkpoint feeds

The floating-point `.pth` can be loaded into the Ours-S model code to predict a mask in PyTorch. It also starts the deployment model. The student loaded the floating-point weights into the Brevitas version, calibrated it, then fine-tuned it with quantization active. The FINN export script loads the resulting INT8 checkpoint and writes a QONNX graph. The checkpoint stores learned values and training state. The exported graph describes the operations, weights, and quantization needed to run the model. [Calibration and fine-tuning job](nas/slurm/qat_12_dense_relu_warmstart150ep_bilinear_uniform_int468_ft15ep_array.job) · [QONNX export script](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/finn_export_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep.py)

~~~text
FP32 checkpoint + Ours-S model code → predict a mask in PyTorch
FP32 checkpoint → Brevitas calibration and fine-tuning → INT8 checkpoint → QONNX → FINN
~~~

### Discussion record

**Your explanation or example** — You described training as classification with backpropagation. Here it predicts a class for each pixel, with an overlap term in the loss as well.

**Questions and clarifications** — You asked whether the saved PyTorch checkpoint goes to ONNX. We traced its two immediate uses, floating-point inference and the start of quantization in Brevitas. We kept the training hyperparameter experiments for a later discussion.

**Completion** — Checked off on 2 December 2026 after the checkpoint handoff discussion. [Stage 02 in the checklist](pass_1_checklist.md#02-train-the-floating-point-model)

## 03 Run one image through saved weights

Ran on CPU on **2 December 2026** using test image 279 from Stage 01 and the saved FP32 Ours-S checkpoint from Stage 02. The script normalized the grayscale intensities, loaded the learned weights into the model, and ran it in inference mode. The model produced **five scores at each pixel**. The highest score picks the label at that pixel, giving the **512 × 512 class-ID mask**. [Example script](pass_1_examples/run_saved_weights.py) · [Predicted mask](pass_1_examples/saved_weights/predicted_mask.png)

![Source angiogram, reference annotation, and floating-point Ours-S predicted mask side by side](pass_1_examples/saved_weights/comparison.png)

The upper branch annotated in **blue (LCX)** is largely predicted in **red (LAD)**. Of the 2,179 LCX pixels in the reference, the model called 1,670 LAD and 509 background. This explains how the model recognized much of the vessel area while getting the branch identity wrong. Yellow marks the left main. [Image and score record](pass_1_examples/saved_weights/metrics.json)

### Overlap and agreement

| What we compared | Result |
| --- | ---: |
| Any vessel in the prediction and annotation | Dice **0.8143** |
| LAD in the prediction and annotation | Dice **0.6843** |
| LCX in the prediction and annotation | Dice **0.0000** |
| Left main in the prediction and annotation | Dice **0.8215** |
| First PyTorch prediction and a second run with the same weights and input | **262,144 out of 262,144** pixel labels matched |

RCA is absent from both masks for this image. The repo's scoring convention gives that empty pair a Dice of 1.0. All the per-class and vessel-only scores reproduced the offline audit for this case. [Audit scores for the same case](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/precision-full/FP32_per_case.csv)

Dice here compares the prediction with the **human annotation**. Agreement compares **two model outputs** on the same input. For an export check, we use the same weights and input on both sides and compare the exported graph's result with its PyTorch reference.

### Replay command

From the repository root in PowerShell, run the example with the existing CPU Python environment.

~~~powershell
.\.venv\Scripts\python.exe -B .\pass_1_examples\run_saved_weights.py
~~~

### Discussion record

**Your explanation or example** — To record after discussion.

**Questions and clarifications** — To record as they come up.

**Completion** — Example ran on 2 December 2026. Checked off on 4 December 2026 when you asked to continue to the graph. [Stage 03 in the checklist](pass_1_checklist.md#03-run-one-image-through-saved-weights)

## 04 Read an ONNX graph

Opened **4 December 2026** using the QONNX graph verified in the offline audit. Stage 03 ran the floating-point checkpoint in PyTorch. This file came from the later INT8 checkpoint and includes the quantization operations. It uses the same Ours-S model family. [Audited QONNX graph](/F:/DEV/FINN-Replay/repo/dataflow/builds/replay_cpu_export_20261201_163818_618/outputs/quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in.onnx) · [Export check](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/fresh-int8-export.log)

### What the graph contains

A **node** is an operation such as a convolution. Its named **tensors** are the arrays it reads and writes. The output name of one node appears as the input name of its consumer. An **initializer** is a value supplied by the file, such as a learned filter or a fixed scale. This export stores some initializer data in the adjacent `.onnx.data` file.

| Port | Shape | What it carries |
| --- | --- | --- |
| `global_in` | `[1, 1, 512, 512]` | One encoded grayscale image, with values from 0 to 255 |
| `global_out` | `[1, 5, 512, 512]` | Five class scores per pixel. Choose the largest score afterward to make a label mask |

Read those shapes as **batch, channels, height, width**. Both ports declare float32 as their ONNX tensor type. The graph also includes FINN annotations for the intended hardware representation, such as `UINT8` on the input. The first `Sub`, `Mul`, and `Quant` nodes prepare those input values for the first block.

### Follow the first two branches

~~~text
Prepared input [1, 1, 512, 512]
   ├─ Conv_0      [1, 3, 256, 256] → Quant_91 ─┐
   └─ MaxPool_0   [1, 1, 256, 256] → Quant_92 ─┴─ Concat_0 [1, 4, 256, 256]
~~~

`Conv_0` takes the prepared image and a second tensor of shape `[3, 1, 3, 3]`. It gets that tensor from `Quant_0`, which reads the stored weights. It applies three 3 × 3 filters, each reading the one input channel. A stride of two moves the filter two pixels at a time, producing three 256 × 256 feature maps. The parallel max-pool branch produces one more map. `Concat_0` joins the three maps and the one map along the channel dimension.

### Open the full graph in Netron

The local Netron viewer opens the audited graph and reads the adjacent `.onnx.data` file from the same directory. Press **Ctrl+F** to find `Conv_0` or `Concat_0`, then click a node to see its inputs, outputs, shapes, and settings. The viewer runs on this PC. [Open local Netron](http://127.0.0.1:8765/) · [Netron browser version](https://netron.app/)

To restart the local viewer after it closes, run the installed Netron from PowerShell.

~~~powershell
netron --host 127.0.0.1 --port 8765 'F:/DEV/FINN-Replay/repo/dataflow/builds/replay_cpu_export_20261201_163818_618/outputs/quantEnet_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep_u8in.onnx'
~~~

### Inspect selected nodes in VS Code

From the repository root, run the inspector in the PowerShell terminal. It reads the graph and prints each selected node's input, output, shape, and producer.

~~~powershell
.\.venv\Scripts\python.exe -B .\pass_1_examples\inspect_onnx.py Quant_0 Conv_0 MaxPool_0 Concat_0
~~~

The graph has **549 operations**. The first block is enough to see how to follow a connection through the file. A **graph rewrite** changes which operations represent a computation. For example, the project’s CPU export tool can fold a fixed inference-time batch-normalization step into an eligible convolution's weights and bias. Comparing model outputs on the same input is how we check that such a rewrite preserves the behavior we need. [Inspector](pass_1_examples/inspect_onnx.py) · [Example graph rewrite](report/hw/benchmark/export_int8_qcdq.py#L50)

### Discussion record

**Your explanation or example** — To record after discussion.

**Questions and clarifications** — To record as they come up.

**Completion** — Checked off on 4 December 2026 after inspecting the graph, opening it in Netron, and moving to quantization. [Stage 04 in the checklist](pass_1_checklist.md#04-read-an-onnx-graph)

## 05 Add uniform quantization with Brevitas

Opened **4 December 2026** using two nodes feeding the first convolution. **Weights** are the learned filter values. **Activations** are the values that flow between operations as an image goes through the model. In this block, `Quant_0` quantizes the convolution weights and `Quant_90` quantizes the input activations. [Open local Netron](http://127.0.0.1:8765/)

### One weight on the INT8 grid

Quantization snaps a value to a grid. The **scale** is the spacing between levels. The **bit width** limits the number of integer codes on that grid. The first weight quantizer in the saved graph uses a scale of about **0.0027883**, meaning each increment of one in the integer code moves that far in real-value units.

| What the saved `Quant_0` did | Value |
| --- | ---: |
| One learned weight before rounding | 0.23848887 |
| Divide by the scale | ≈ 85.53 |
| Round to the nearest integer code | **86** |
| Multiply the code by the scale | **0.23979269** |

These are values from evaluating the graph's quantization operation on its stored filter. **Uniform INT8** means all 85 weight assignments and 110 activation assignments in this plan use eight bits. The scale can differ between quantizers. For example, the first input activation quantizer uses about **0.02754**. [Uniform INT8 bit assignments](ILP/artifacts/S12_dense_bilinear_512_uniform_v1/layer_bits_SITES_uniform_int8.json)

### How the student got the INT8 checkpoint

1. **Load the FP32 weights into the Brevitas version of Ours-S.** Brevitas adds quantizers at the weight and activation sites.
2. **Calibrate on representative images.** Run images through the model so the quantizers can set initial activation scales for the ranges seen in practice. The calibration pass uses forward passes without backpropagation. The audit replay used all 1,200 development images and produced a separate calibrated checkpoint. [CPU calibration record](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/calibration-int8/result.json)
3. **Fine-tune with the quantizers active.** During quantization-aware training, or **QAT**, the forward pass simulates the rounding. Backpropagation can then adjust the trainable values so the model adapts to those rounded values. The saved INT8 checkpoint from this training is what the project exported to QONNX. [Original calibration and QAT job](nas/slurm/qat_12_dense_relu_warmstart150ep_bilinear_uniform_int468_ft15ep_array.job)

### Discussion record

**Your explanation or example** — To record after discussion.

**Questions and clarifications** — To record as they come up.

**Completion** — Checked off on 4 December 2026 after reviewing the first quantizer and moving to mixed precision. [Stage 05 in the checklist](pass_1_checklist.md#05-add-uniform-quantization-with-brevitas)

## 06 Choose mixed precision

Opened **4 December 2026** using the saved `mixed_468` experiment. Mixed precision lets different tensors use different bit widths. A single convolution can use one width for its learned **weights** and another for the **activation** it receives. The architecture still has the same layers and channels.

### What the student assigned

| Convolution in the saved plan | Weight bits | Input activation bits |
| --- | ---: | ---: |
| `initial.conv` | 8 | 8 |
| `stage2.2.conv` | 8 | 6 |
| `stage2.3.expand.0` | 6 | 6 |

The solver could choose from **4, 6, or 8 bits**. The saved assignment used **6 and 8 bits**. Of the 85 listed weight sites, 3 got six bits and 82 got eight. Of the 110 listed activation sites, 61 got six and 49 got eight. [Saved layer plan](ILP/artifacts/S12_512_ablation_v2/cap40_fps150/mixed_468/layer_bits_folding_mixed_468.json) · [Brevitas site assignments](ILP/artifacts/S12_512_ablation_v2/cap40_fps150/mixed_468/layer_bits_SITES_mixed_468.json)

### How the plan became a trained model

1. The student estimated where rounding weights or activations would hurt the training objective most. Those estimates give the solver a reason to protect some tensors with more bits.
2. The solver searched for a plan under modeled limits of **40% of each FPGA resource** and a **150 FPS target**. The student converted the resulting layer choices into the bit assignments for individual Brevitas quantizers. [Replayed solver results](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/solver/cap40_150fps/results.json) · [Layer-to-site conversion](ILP/expand_layer_bits.py)
3. The mixed-precision training job read that JSON, loaded the same FP32 starting checkpoint, and ran calibration followed by quantization-aware fine-tuning, just as in Stage 05. [Mixed-precision training job](nas/slurm/qat_12_dense_relu_warmstart150ep_bilinear_ablation_v2_cap40_fps150_mixed468_ft15ep.job)

### What the comparison showed

| Software test on 300 images | Historical Dice | Fresh CPU Dice |
| --- | ---: | ---: |
| Uniform INT6 | 0.7712 | 0.7820 |
| Mixed 6/8 assignment | 0.7843 | 0.7872 |

The mixed checkpoint scored higher in both evaluations. The gap was about **1.31 Dice points** in the historical software results and **0.52 points** in the CPU replay. The 40% limit was part of the solver's resource model. The saved sum of separately synthesized partitions for the mixed plan reached about **47.5% of LUTs** and **41.5% of block RAM**. The deployed graph we inspected in Stage 04 follows the separate uniform INT8 build. [Historical scores](report/hw/constrained_builds/dice_scores.csv) · [CPU replay](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/precision-comparison.csv) · [Estimated and synthesized resource counts](report/hw/constrained_builds/modelled_vs_real_cost.csv)

### What mixed precision gained and cost relative to INT8

The closest comparison uses the same Ours-S architecture and **150 FPS target at 100 MHz**. The solver found the mixed plan under the modeled 40% caps. The comparable uniform INT8 plan used relaxed caps after the 40% solve was infeasible. Each plan configured its own hardware parallelism and queues, so the numbers describe the two resulting designs. [Build comparison and assumptions](dataflow/builds/S12_512_ablation_v2/README.md)

| Metric | Uniform INT8 | Mixed 6/8 | Change with mixed |
| --- | ---: | ---: | ---: |
| LUTs, summed over eight separately synthesized partitions | 195,146 | 109,472 | **−43.9%** |
| Registers, same synthesis reports | 144,661 | 116,681 | −19.3% |
| Block RAM, in BRAM18 equivalents | 191 | 259 | **+35.6%** |
| DSP slices | 167 | 280 | **+67.7%** |
| FINN estimated streaming throughput at 100 MHz | 169.2 FPS | 169.2 FPS | Same |
| Time for one frame in combined RTL simulation at 100 MHz | 20.74 ms | 22.39 ms | **+8.0%** |
| Historical software Dice, 300 test images | 0.7930 | 0.7843 | **−0.87 points** |
| Fresh CPU Dice, same test set | 0.7916 | 0.7872 | **−0.44 points** |

The mixed plan saved about **86,000 LUTs** while using more on-chip memory and dedicated arithmetic units. The throughput number is an estimate for a stream of frames. The RTL time measures one frame, including the time to fill and drain the pipeline. Board-level speed for this pair remains unmeasured. [Synthesis counts](report/hw/constrained_builds/synth_utilization.csv) · [Build timing and RTL results](dataflow/builds/S12_512_ablation_v2/README.md) · [Historical Dice](report/hw/constrained_builds/dice_scores.csv) · [CPU Dice](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/precision-comparison.csv)

### Why DSP use and clock headroom changed

Both plans told FINN to use DSPs for convolution arithmetic. The solver also chose how to arrange parallel work. **PE** counts parallel output channels and **SIMD** counts parallel inputs per output. FINN's RTL convolution core can pack two output lanes that share an input into one DSP.

The saved `regular1.0.reduce.0` convolution uses **8-bit weights and 8-bit activations in both plans**. The uniform plan uses PE 2 and SIMD 1, so it packs the two output lanes into **one modeled DSP**. The mixed plan uses PE 1 and SIMD 2, which uses **two modeled DSPs** for the same two multiplies per step. Both entries have the same estimated cycle count. This is a folding change within a layer that kept its precision. [Uniform INT8 plan](ILP/artifacts/S12_512_ablation_v2/relaxed_fps150/uniform_int8/layer_bits_folding_uniform_int8.json#L393) · [Mixed plan](ILP/artifacts/S12_512_ablation_v2/cap40_fps150/mixed_468/layer_bits_folding_mixed_468.json#L393) · [DSP packing model](ILP/finn_cost_model.py#L624)

The routed timing reports show a concrete reason for the higher **partition clock estimate**. Uniform INT8 was limited by partition 3, where one address signal in a convolution window buffer drove **4,488 loads** in distributed LUT memory. Routing that signal took **7.688 ns**. The mixed plan put that window buffer in dedicated block RAM, and partition 3's new worst data path was **2.934 ns** end to end. Partition 7 then limited the mixed plan. This explains the timing difference in those partitions. The two designs changed precision, parallelism, and memory placement together. [Uniform partition 3 configuration](dataflow/builds/S12_512_ablation_v2/relaxed_fps150/uniform_int8/8way/hawq_folding_config_partition3.json#L77) · [Mixed partition 3 configuration](dataflow/builds/S12_512_ablation_v2/cap40_fps150/mixed_468/8way/hawq_folding_config_partition3.json#L79) · [Partition resource and timing results](report/hw/constrained_builds/synth_utilization.csv)

The two routed timing reports are in the recovered FINN workspace under `finn_build_tmp/S12_dense_512_bilinear_int8_fps150_v1/GenericPartition_3/synth_out_of_context_t7szyi72` and `finn_build_tmp/S12_dense_512_bilinear_mixed468_cap40_v1/GenericPartition_3/synth_out_of_context_y0918704`. In each, open `results_GenericPartition_3_wrapper/vivadocompile/vivadocompile.runs/impl_1/GenericPartition_3_wrapper_timing_summary_routed.rpt` and go to line 227.

### Discussion record

**Your explanation or example** — To record after discussion.

**Questions and clarifications** — You asked how the mixed plan compares with uniform INT8 on resource use, speed, and accuracy, then why the DSP count and partition clock estimate changed. We traced an unchanged 8-bit convolution with different parallelism and the routed window-buffer paths for both versions of partition 3.

**Completion** — First-pass discussion complete. You chose to continue and revisit the solver, memory placement, and routing in a later pass. [Stage 06 in the checklist](pass_1_checklist.md#06-choose-mixed-precision)

## 07 Export and check the quantized model

**Date** — 4 December 2026

The exporter loads the saved uniform INT8 checkpoint into the PyTorch model. The checkpoint supplies the learned weights and scales. The INT8 settings file supplies the bit widths. Brevitas writes a `.onnx` graph with the model's operations and quantization rules, plus a `.onnx.data` file with tensor data. Keep the two files together. This is the same QONNX graph we opened in Stage 04. [Exporter](dataflow/builds/S12_dense_512_bilinear_int8_maxfps_v1/finn_export_S12_dense_512_bilinear_int8_maxfps_v1_ft15ep.py) · [INT8 settings](ILP/artifacts/S12_dense_bilinear_512_uniform_v1/layer_bits_SITES_uniform_int8.json)

We reused that graph and ran Stage 03's angiogram, `test_279_p0000`, through both the **INT8 PyTorch model** and the **INT8 QONNX graph**. Both received the same encoded input values from 0 to 255. We picked the highest-scoring class per pixel in each output and compared the two masks.

**Result** — The export check passed in **12.5 seconds on CPU**. The masks agreed on **99.9657%** of pixels, with **90 differences out of 262,144**. The saved `.npz` contains the encoded input, the PyTorch prediction used for the export comparison, and the dataset's reference mask used for Dice. The result measures how closely the export reproduced PyTorch's predictions on this image. [Run log](pass_1_examples/quantized_export/parity.log) · [Saved reference](pass_1_examples/quantized_export/test_279_p0000_reference.npz)

Run the one-image check from the repository root. [Replay script](pass_1_examples/check_quantized_export.py)

```powershell
& .\.venv\Scripts\python.exe -B -X utf8 .\pass_1_examples\check_quantized_export.py
```

The December 1 audit produced the graph from the same checkpoint and checked it on a separate validation image, `val_5_p0000`. That export and check took **68.2 seconds** and reached **99.9592%** pixel agreement. [Audit](</F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/AUDIT.md>) · [Export log](</F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/fresh-int8-export.log>)

```powershell
& 'F:\DEV\FINN-Replay\Invoke-Replay.ps1' -Step Export -Cases 1
```

**Completion** — One-image CPU check passed. You chose to continue to FINN. [Stage 07 in the checklist](pass_1_checklist.md#07-export-and-check-the-quantized-model)

## 08 Follow the graph into FINN

**Date** — 7 December 2026

FINN starts with the checked QONNX graph and the project's saved hardware settings. It turns model operations into blocks that pass data to one another as a stream. For example, in the first convolution, one block collects the pixel windows and another multiplies each window by the weights and sums the results. At the end, a block called `LabelSelect` picks the class with the highest score so the accelerator returns one class ID per pixel. This moves the per-pixel class selection we did in Python in Stage 07 into the FPGA. [FINN graph conversion](dataflow/finn_s12_preamble.py) · [Per-partition build](dataflow/finn_s12_build.py)

The project chose eight partitions because building a single large block was slow. The largest middle section remained slow even in the earlier five-way split, so it was split into four. Each partition can be built and simulated separately. The deployed partitions run as one pipeline on the ZCU106, with each stage passing feature data to the next. [Partition boundaries](dataflow/finn_stage_partition.py#L550) · [Earlier build rationale](dataflow/finn_enet_ip_build_partitioned_8way.py)

| Tool | What to look for | Saved example |
| --- | --- | --- |
| FINN and Vivado/Vitis HLS 2022.2 | A lowered ONNX graph for each partition and eight reusable hardware blocks, called IP in Vivado. An IP directory contains the generated circuit and a `component.xml` that describes it to Vivado. | [Eight IP locations](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/hardware/fresh-assembled-paths.txt) |
| Vivado 2022.2 | The board design connects the eight blocks, clocks, and DMA blocks that transfer data between memory and the accelerator. The `.bit` configures the FPGA. The `.xsa` passes the hardware description, including the processor's device addresses and the same bitstream, to Vitis. | [Bitstream](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/fresh-system-handoff/audit_zcu106.bit) · [XSA](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/fresh-system-handoff/audit_zcu106.xsa) |
| Vitis 2022.2 | The XSA defines the platform used to build the startup program and the collector for the board's Arm processor. The collector accepts images from the PC, sends them to the accelerator, and returns masks. | [Startup ELF](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/firmware-fresh/fsbl_a53.elf) · [Collector ELF](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/firmware-fresh/collector/audit_collector.elf) |

### Local check

We inspected the December 1 build in the running `finn_persistent` container at FINN revision `f1dba9747`. In **2.71 seconds**, the script confirmed that the graph and its tensor data match the Stage 07 hashes and found all eight packaged blocks. Partition 0 receives the 512 × 512 image and produces four 256 × 256 feature maps. Partition 7's `LabelSelect` produces the 512 × 512 class mask. The recovered artifact paths are under `/home/thelegendiv/finn/notebooks/enet/replay_runs/audit_20261201_163740_105` in the container. [Inspection script](pass_1_examples/inspect_finn_handoff.py)

```powershell
Get-Content -Raw .\pass_1_examples\inspect_finn_handoff.py |
    docker exec -i -e HOME=/tmp/home_dir finn_persistent python3 -B -
```

The Windows checks passed the audit's Vivado export verifier, including a byte-for-byte match between the standalone bitstream and the one inside the XSA. The XSA supplied to Vitis matched that handoff, and Vitis's ELF reader confirmed both saved executables target AArch64. Their hashes matched the firmware manifest. These checks read the artifacts from the earlier build. [Export verification](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/claims/system-export-verifier/fresh-system-verification.json) · [Firmware manifest](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/firmware-fresh/firmware-manifest.json)

The December 1 build also tested two images in simulations of all eight partitions. Every compared value at the partition outputs matched the software reference. The physical board run with the audit package belongs to Pass 2. [Audit](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/AUDIT.md) · [Simulation results](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/hardware/fresh-golden-summary.json)

**Completion** — Local inspection and artifact checks passed. On 7 December 2026 you chose to continue to Pass 2. [Stage 08 in the checklist](pass_1_checklist.md#08-follow-the-graph-into-finn)

## Entry format for the next stage

Use the checklist's stage number and title. Record the date, the files or commands we actually looked at, your explanation or example, and any questions and answers. Note the decision to continue or revisit the stage.
