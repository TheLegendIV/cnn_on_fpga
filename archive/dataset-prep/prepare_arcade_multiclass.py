#!/usr/bin/env python
"""Build an nnUNet-style raw dataset from ARCADE COCO annotations, with
segment category ids grouped into multiple foreground classes (e.g.
LAD/RCA/LCX/LM) instead of prepare_arcade.py's single binary vessel mask.

Same grid-tiling nnUNet-case layout as prepare_arcade.py (imagesTr/labelsTr
for train+val, imagesTs/labelsTs for test, "{split}_{stem}_p{row}{col}" /
"..._b{row}{col}" case ids); only the mask construction differs. --groupings
takes coco2png.py's "id,id,...;id,id,...;..." syntax, e.g. for the standard
SYNTAX segment numbering:

    --groupings "6,7,8,9,10,11,12;1,2,3,4,20,21,22,23;13,14,15,24,16,17,18,25,19;5"
    --class-names LAD,RCA,LCX,LM

(category ids here are the ARCADE COCO category "id" field, not the segment
name string -- e.g. id 10's name is "9a", id 11's name is "10", etc.)

Each polygon is rasterized with its group's class id as fill value and
merged via np.maximum, so on overlap the higher class id wins -- the same
convention coco2png.py's write_masks already uses. Categories not present in
any group (e.g. "stenosis") are dropped, same as prepare_arcade.py's default
category exclusion.

--resize N resizes each output patch to NxN after cropping (image: BILINEAR,
mask: NEAREST) -- e.g. --grid 1x1 --resize 256 for whole-image 256x256
patches with the same 4 classes as Dataset509_ARCADE_1x1_4c.
"""
import argparse
import json
import sys
from pathlib import Path
from typing import Dict, List, Optional, Tuple

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parent))
from coco2png import build_annotations_index, build_image_index, load_coco, parse_groups, polygon_to_mask
from patch_grid import Box, layer1_boxes, layer2_boxes
from prepare_arcade import to_grayscale

REPO_ROOT = Path(__file__).resolve().parents[2]
ARCADE_ROOT = Path(__file__).resolve().parent / "ARCADE" / "data"
NNUNET_RAW = REPO_ROOT / "data" / "nnUNet_raw"

SPLITS = ("train", "val", "test")
DEFAULT_GROUPINGS = "6,7,8,9,10,11,12;1,2,3,4,20,21,22,23;13,14,15,24,16,17,18,25,19;5"
DEFAULT_CLASS_NAMES = ["LAD", "RCA", "LCX", "LM"]


def build_multiclass_mask(img_info: Dict, ann_index: Dict[int, List[Dict]], category_map: Dict[int, int]) -> np.ndarray:
    width = int(img_info["width"])
    height = int(img_info["height"])
    mask = np.zeros((height, width), dtype=np.uint8)

    for ann in ann_index.get(img_info["id"], []):
        class_id = category_map.get(int(ann.get("category_id", 0)))
        if class_id is None:
            continue

        segmentation = ann.get("segmentation", [])
        if not isinstance(segmentation, list):
            continue

        part = polygon_to_mask(segmentation, width, height, fill_value=class_id)
        mask = np.maximum(mask, part)

    return mask


def save_patch(
    image_arr: np.ndarray,
    mask_arr: np.ndarray,
    box: Box,
    images_out: Path,
    labels_out: Path,
    case_id: str,
    resize: Optional[int] = None,
) -> None:
    x0, y0, x1, y1 = box
    image_patch = Image.fromarray(image_arr[y0:y1, x0:x1], mode="L")
    mask_patch = Image.fromarray(mask_arr[y0:y1, x0:x1], mode="L")

    if resize is not None:
        # BILINEAR for the grayscale image is fine; the mask MUST use NEAREST
        # so resampling never invents in-between label ids at class borders.
        image_patch = image_patch.resize((resize, resize), Image.BILINEAR)
        mask_patch = mask_patch.resize((resize, resize), Image.NEAREST)

    image_patch.save(images_out / f"{case_id}_0000.png")
    mask_patch.save(labels_out / f"{case_id}.png")


def process_split(
    split: str,
    source_dir: Path,
    images_out: Path,
    labels_out: Path,
    cols: int,
    rows: int,
    include_layer2: bool,
    category_map: Dict[int, int],
    resize: Optional[int] = None,
) -> List[str]:
    json_path = source_dir / split / "annotations" / f"{split}.json"
    images_dir = source_dir / split / "images"

    coco = load_coco(json_path)
    image_index = build_image_index(coco.get("images", []))
    ann_index = build_annotations_index(coco.get("annotations", []))

    case_ids: List[str] = []

    for img_info in [image_index[k] for k in sorted(image_index)]:
        file_name = img_info["file_name"]
        img_path = images_dir / file_name

        with Image.open(img_path) as im:
            gray = np.array(to_grayscale(im))

        mask = build_multiclass_mask(img_info, ann_index, category_map)
        width, height = int(img_info["width"]), int(img_info["height"])
        stem = Path(file_name).stem

        for r, row_boxes in enumerate(layer1_boxes(width, height, cols, rows)):
            for c, box in enumerate(row_boxes):
                case_id = f"{split}_{stem}_p{r:02d}{c:02d}"
                save_patch(gray, mask, box, images_out, labels_out, case_id, resize)
                case_ids.append(case_id)

        if include_layer2 and cols > 1 and rows > 1:
            for r, row_boxes in enumerate(layer2_boxes(width, height, cols, rows)):
                for c, box in enumerate(row_boxes):
                    case_id = f"{split}_{stem}_b{r:02d}{c:02d}"
                    save_patch(gray, mask, box, images_out, labels_out, case_id, resize)
                    case_ids.append(case_id)

    return case_ids


def build_dataset(
    dataset_id: int,
    source: str,
    cols: int,
    rows: int,
    include_layer2: bool,
    category_map: Dict[int, int],
    class_names: List[str],
    dataset_name: Optional[str] = None,
    resize: Optional[int] = None,
) -> Tuple[Path, List[str], List[str], List[str]]:
    n_classes = len(class_names)
    source_dir = ARCADE_ROOT / source
    name = dataset_name or f"Dataset{dataset_id:03d}_ARCADE_{cols}x{rows}_{n_classes}c"
    out_root = NNUNET_RAW / name

    images_tr = out_root / "imagesTr"
    labels_tr = out_root / "labelsTr"
    images_ts = out_root / "imagesTs"
    labels_ts = out_root / "labelsTs"
    for d in (images_tr, labels_tr, images_ts, labels_ts):
        d.mkdir(parents=True, exist_ok=True)

    train_cases = process_split("train", source_dir, images_tr, labels_tr, cols, rows, include_layer2, category_map, resize)
    val_cases = process_split("val", source_dir, images_tr, labels_tr, cols, rows, include_layer2, category_map, resize)
    test_cases = process_split("test", source_dir, images_ts, labels_ts, cols, rows, include_layer2, category_map, resize)

    labels = {"background": 0}
    labels.update({name: idx + 1 for idx, name in enumerate(class_names)})

    dataset_json = {
        "channel_names": {"0": "grayscale"},
        "labels": labels,
        "numTraining": len(train_cases) + len(val_cases),
        "file_ending": ".png",
        "name": name,
    }
    (out_root / "dataset.json").write_text(json.dumps(dataset_json, indent=2))

    splits_final = [{"train": sorted(train_cases), "val": sorted(val_cases)}]
    (out_root / "splits_final.json").write_text(json.dumps(splits_final, indent=2))

    return out_root, train_cases, val_cases, test_cases


def parse_grid(value: str) -> Tuple[int, int]:
    cols_str, _, rows_str = value.lower().partition("x")
    return int(cols_str), int(rows_str)


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    parser.add_argument("--dataset-id", type=int, default=509)
    parser.add_argument("--source", choices=["syntax", "stenosis"], default="syntax")
    parser.add_argument("--grid", type=parse_grid, default="6x6", help="cols x rows, e.g. 6x6")
    parser.add_argument("--layer2", action="store_true", help="also generate border-straddling layer-2 patches")
    parser.add_argument(
        "--groupings",
        default=DEFAULT_GROUPINGS,
        help="Semicolon-separated groups of category ids, e.g. '1,2,3;4,5'. "
        "Each group becomes foreground class 1, 2, ... in listed order "
        f"(default: {DEFAULT_GROUPINGS!r}).",
    )
    parser.add_argument(
        "--class-names",
        default=",".join(DEFAULT_CLASS_NAMES),
        help=f"Comma-separated class names matching --groupings order (default: {','.join(DEFAULT_CLASS_NAMES)}).",
    )
    parser.add_argument("--name", help="Override the generated dataset folder name")
    parser.add_argument(
        "--resize",
        type=int,
        help="Resize each output patch to this many pixels square (e.g. 256). "
        "Image uses BILINEAR, mask uses NEAREST to keep label ids exact. "
        "Default: no resize (native ARCADE resolution).",
    )
    return parser.parse_args()


def main() -> None:
    args = parse_args()
    cols, rows = args.grid
    category_map = parse_groups(args.groupings)
    class_names = [n.strip() for n in args.class_names.split(",") if n.strip()]

    n_groups = len(set(category_map.values()))
    if n_groups != len(class_names):
        raise ValueError(f"--groupings has {n_groups} group(s) but --class-names has {len(class_names)} name(s)")

    out_root, train_cases, val_cases, test_cases = build_dataset(
        dataset_id=args.dataset_id,
        source=args.source,
        cols=cols,
        rows=rows,
        include_layer2=args.layer2,
        category_map=category_map,
        class_names=class_names,
        dataset_name=args.name,
        resize=args.resize,
    )

    print(f"Wrote dataset to {out_root}")
    print(f"classes: {dict(zip(class_names, range(1, len(class_names) + 1)))}")
    print(f"train={len(train_cases)} val={len(val_cases)} test={len(test_cases)}")


if __name__ == "__main__":
    main()
