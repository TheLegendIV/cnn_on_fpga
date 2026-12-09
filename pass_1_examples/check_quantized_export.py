"""Compare the audited INT8 QONNX graph with PyTorch on the Stage 03 angiogram."""

import json
from math import isclose
from pathlib import Path
from time import perf_counter

import numpy as np
import torch

from inspect_onnx import MODEL
from run_saved_weights import CASE, DATA, DATASET, config

from dataflow.verify_export import check_onnx
from img_intf.utils.preprocess import load_profile, png_to_u8
from nnunetv2.nets.LayerQuantEnetFINN import LayerQuantEnetFINN
from segmentation_topology import load_class_id_mask

AUDIT = Path("F:/DEV/FINN-Replay/runs/audit_20261201_163740_105")
PROFILE = "s12_512_bilinear_int8_maxfps"
OUTPUT = Path(__file__).resolve().parent / "quantized_export"


def main():
    started = perf_counter()
    torch.set_num_threads(2)
    torch.set_num_interop_threads(2)

    manifest = json.loads((AUDIT / "software/precision-full/summary.json").read_bytes())
    variant = next(entry for entry in manifest["variants"] if entry["model"] == "INT8")
    bits = json.loads(Path(variant["bits"]).read_bytes())
    model = LayerQuantEnetFINN.from_pretrained(
        variant["checkpoint"],
        bits["layer_weight_bits"],
        bits["layer_act_bits"],
        in_channels=config.IN_CHANNELS,
        out_channels=config.OUT_CHANNELS,
        channels=config.CHANNELS,
        bottlenecks_per_stage=config.BOTTLENECKS_PER_STAGE,
        context_pattern=config.CONTEXT_PATTERN,
        decoder_type=config.DECODER_TYPE,
        uint8_input=True,
    ).eval()
    if not isclose(model.bind_input_scale(), load_profile(PROFILE)[0], rel_tol=1e-6):
        raise ValueError(f"Input profile {PROFILE} does not match the checkpoint scale")

    raw = DATA / "nnUNet_raw" / DATASET
    image = png_to_u8(raw / "imagesTs" / f"{CASE}_0000.png", PROFILE)
    labels = load_class_id_mask(raw / "labelsTs" / f"{CASE}.png", binarize=False)
    if image.shape != (512, 512) or labels.shape != image.shape:
        raise ValueError(f"Expected a matching 512 x 512 image and mask, got {image.shape} and {labels.shape}")
    with torch.inference_mode():
        scores = model(torch.from_numpy(image.astype(np.float32))[None, None])
        prediction = scores.argmax(dim=1)[0].numpy().astype(np.uint8)

    OUTPUT.mkdir(exist_ok=True)
    reference = OUTPUT / f"{CASE}_reference.npz"
    np.savez_compressed(reference, u=image[None], pred=prediction[None], gt=labels[None], n_onnx=1)
    print(f"Checkpoint: {variant['checkpoint']}")
    print(f"Graph: {MODEL}")
    print(f"Reference: {reference}")
    print(f"Case: {CASE}, scores: {list(scores.shape)}, pixels: {image.size:,}")
    check_onnx(reference, MODEL, CASE)
    print(f"Export check passed on CPU in {perf_counter() - started:.1f} seconds.")


if __name__ == "__main__":
    main()
