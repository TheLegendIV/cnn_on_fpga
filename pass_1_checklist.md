# Pass 1 learning checklist

Start with what the angiography model does and follow one image from the trained model to an export we can run locally. Work through one stage at a time. After we discuss the stage, check it off when you say the idea makes sense and capture your explanation or clarification in the learning log. An open question can stay with the stage. [Learning log](pass_1_learning_log.md) · [Four-pass roadmap](knowledge_transfer_roadmap.md)

### 01 Angio task and model choice

- [x] Describe what goes into the model and what the mask contains. Place the early LightM-UNet prototype, the original ENet baseline, and Ours-S in order. Explain why the student narrowed ENet and name one experiment that tested an architecture change.

Look at one grayscale angiogram and its colored reference mask. Compare LightM-UNet, the original ENet baseline, and Ours-S on the same four-class task. [First discussion](pass_1_learning_log.md#01-angio-task-and-model-choice)

### 02 Train the floating-point model

- [x] Trace how an image and its reference mask become a training example. Explain what training, validation, and testing contribute, and what the saved checkpoint contains.

Use the saved split and training job to follow a batch, a prediction, a loss, and a weight update. Identify which checkpoint was carried forward. [Stage 02 discussion](pass_1_learning_log.md#02-train-the-floating-point-model) · [FP32 training job](nas/slurm/stage_12_dense_relu_warmstart150ep.job)

### 03 Run one image through saved weights

- [x] Recognize the input image, model scores, predicted mask, and reference mask. Explain the difference between Dice and agreement between two runs.

The CPU example uses the same angiogram as Stage 01. The learning log has the run command, mask comparison, and scores. [Stage 03 example](pass_1_learning_log.md#03-run-one-image-through-saved-weights)

### 04 Read an ONNX graph

- [x] Point to an input, an operation, its weights, and an output in an exported graph. Follow the main path and describe what a graph rewrite changes.

Trace the first convolution and pooling branches of the audited graph. Read their tensor shapes and follow them into the first feature map. [Stage 04 graph walkthrough](pass_1_learning_log.md#04-read-an-onnx-graph)

### 05 Add uniform quantization with Brevitas

- [x] Explain weights, activations, scale, and bit width using one small rounding example. Explain what calibration and quantization-aware training each contribute.

Follow one real weight through `Quant_0`, then trace how the student calibrated and fine-tuned the model. [Stage 05 example](pass_1_learning_log.md#05-add-uniform-quantization-with-brevitas) · [INT8 assignments](ILP/artifacts/S12_dense_bilinear_512_uniform_v1/layer_bits_SITES_uniform_int8.json)

### 06 Choose mixed precision

- [x] Explain why different parts of a model can use different bit widths. Find those assignments in a saved configuration and describe the trade-off the project was testing.

Read a few weight and activation assignments and compare the saved mixed model with the uniform builds. Revisit solver choices, memory placement, and routing in a later pass. [Stage 06 example](pass_1_learning_log.md#06-choose-mixed-precision) · [Mixed precision settings](ILP/artifacts/S12_512_ablation_v2/cap40_fps150/mixed_468/layer_bits_SITES_mixed_468.json)

### 07 Export and check the quantized model

- [x] Trace the saved INT8 checkpoint through export to QONNX. Identify its quantization information, weights, and reference output. Explain what running the PyTorch and QONNX versions on the same input verifies.

Follow the audited CPU export and replay the comparison on the Stage 03 angiogram. [Stage 07 walkthrough](pass_1_learning_log.md#07-export-and-check-the-quantized-model) · [CPU export log](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/software/fresh-int8-export.log)

### 08 Follow the graph into FINN

- [x] Explain what FINN takes in, why this design is split into partitions, and which artifact is used at each handoff to Vivado and Vitis.

Follow the saved graph, partition IP, bitstream, XSA, and firmware through the handoffs. The walkthrough records the short check in the recovered environment. Board work belongs to Pass 2. [Stage 08 walkthrough](pass_1_learning_log.md#08-follow-the-graph-into-finn) · [Offline build evidence](/F:/DEV/FINN-Replay/runs/audit_20261201_163740_105/AUDIT.md)

Review the [student's toolchain and configuration files](student_toolchain.md) or continue with the [Pass 2 rebuild runbook](pass_2/README.md).
