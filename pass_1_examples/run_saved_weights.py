"""Replay the saved floating-point Ours-S model on the Stage 03 angiogram."""

import hashlib
import json
import sys
from pathlib import Path
from time import perf_counter

import numpy as np
import torch
from PIL import Image

REPO = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(REPO / directory) for directory in ("", "deployment", "enet", "nas")]

from ILP.configs import config_12_dense_relu_warmstart150ep as config
from img_intf.utils.preprocess import zscore
from img_intf.utils.raw_to_png import PALETTE, overlay, titled
from nnunetv2.nets.ENet import ENet
from segmentation_topology import dice_score, load_class_id_mask

DATA = Path("F:/DEV/FINN-Replay/repo/data")
DATASET = "Dataset509_ARCADE_1x1_4c"
CASE = "test_279_p0000"
CLASSES = ("background", "LAD", "RCA", "LCX", "left main")
OUTPUT = Path(__file__).resolve().parent / "saved_weights"


def save_comparison(gray, reference, prediction):
    tiles = [
        titled(np.repeat(gray[..., None], 3, axis=2), "Input angiogram"),
        titled(overlay(gray, reference), "Reference annotation"),
        titled(overlay(gray, prediction), "FP32 PyTorch prediction"),
    ]
    gap = 4
    panel = Image.new("RGB", (sum(tile.width for tile in tiles) + gap * 2, tiles[0].height), "white")
    for index, tile in enumerate(tiles):
        panel.paste(tile, (index * (tile.width + gap), 0))
    panel.save(OUTPUT / "comparison.png")


def main():
    torch.set_num_threads(2)
    torch.set_num_interop_threads(2)
    raw = DATA / "nnUNet_raw" / DATASET
    image_path = raw / "imagesTs" / f"{CASE}_0000.png"
    reference_path = raw / "labelsTs" / f"{CASE}.png"
    model_run = f"{config.NET_NAME}__nnUNetPlans__2d"
    checkpoint_path = DATA / "nnUNet_results" / DATASET / model_run / "fold_0" / "checkpoint_best.pth"

    with Image.open(image_path) as image:
        gray = np.asarray(image.convert("L"))
    reference = load_class_id_mask(reference_path, binarize=False)
    if gray.shape != (512, 512) or reference.shape != gray.shape:
        raise ValueError(f"Expected matching 512 × 512 images, got {gray.shape} and {reference.shape}")
    model_input = torch.from_numpy(zscore(gray))[None, None]

    model = ENet(
        in_channels=config.IN_CHANNELS,
        out_channels=config.OUT_CHANNELS,
        channels=config.CHANNELS,
        bottlenecks_per_stage=config.BOTTLENECKS_PER_STAGE,
        context_pattern=config.CONTEXT_PATTERN,
        decoder_type=config.DECODER_TYPE,
        use_dilated=True,
        use_asymmetric=config.USE_ASYMMETRIC,
        use_strided=True,
        use_dsc=config.USE_DSC,
        use_prelu=config.USE_PRELU,
    )
    checkpoint = torch.load(checkpoint_path, map_location="cpu", weights_only=False)
    model.load_state_dict(checkpoint["network_weights"], strict=True)
    model.eval()
    with torch.inference_mode():
        started = perf_counter()
        scores = model(model_input)
        forward_seconds = perf_counter() - started
        prediction = scores.argmax(dim=1)[0].numpy().astype(np.uint8)
        repeated = model(model_input).argmax(dim=1)[0].numpy()
    if tuple(scores.shape) != (1, 5, 512, 512):
        raise ValueError(f"Expected five scores per pixel, got {tuple(scores.shape)}")

    metrics = {
        "image": str(image_path),
        "reference": str(reference_path),
        "checkpoint": str(checkpoint_path),
        "checkpoint_sha256": hashlib.sha256(checkpoint_path.read_bytes()).hexdigest(),
        "torch": torch.__version__,
        "input_shape": list(model_input.shape),
        "scores_shape": list(scores.shape),
        "prediction_shape": list(prediction.shape),
        "forward_seconds": forward_seconds,
        "any_vessel_dice": dice_score(reference > 0, prediction > 0),
        "pixels_compared_between_runs": int(prediction.size),
        "different_pixels_between_runs": int(np.count_nonzero(prediction != repeated)),
        "classes": [
            {
                "id": class_id,
                "name": name,
                "reference_pixels": int(np.count_nonzero(reference == class_id)),
                "predicted_pixels": int(np.count_nonzero(prediction == class_id)),
                "dice": dice_score(reference == class_id, prediction == class_id),
            }
            for class_id, name in enumerate(CLASSES)
        ],
    }

    OUTPUT.mkdir(exist_ok=True)
    mask = Image.fromarray(prediction)
    mask.putpalette(PALETTE.flatten().tolist())
    mask.save(OUTPUT / "predicted_mask.png")
    save_comparison(gray, reference, prediction)
    result = json.dumps(metrics, indent=2)
    (OUTPUT / "metrics.json").write_text(result + "\n", encoding="utf-8")
    print(result)


if __name__ == "__main__":
    main()
