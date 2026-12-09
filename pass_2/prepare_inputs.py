"""Prepare one byte-exact input and pin the files for the Ours-S INT8 rebuild."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
import sys
from tempfile import TemporaryDirectory

DATASET = "Dataset509_ARCADE_1x1_4c"
CASE = "test_100_p0000"
PROFILE = "s12_512_bilinear_int8_maxfps"
TRAINER = (
    "nnUNetTrainerLayerQuantEnetFINN_12_dense_relu_bilinear_upsample_256_perlayer_"
    "12_dense_relu_warmstart150ep_bilinear_uniform_int8_perlayer_ft15ep"
)
BASELINE_HASHES = {
    "checkpoint": "a7b33148ff7ef52977f34a1b4f615348cfcd8862d6cf082c5809ed08a1c2e3f7",
    "precision": "e19f88e642aa711ecabd841a418089ccbf7cb8a20bdbb4c4885207423e751b58",
    "hardware_plan": "93eb11ddeb0c7e0ad1f63943b2838cd7b30024287416832a6f42045c11ab4d9f",
    "image": "5693bfe30fb2e22b287d7cc4ba198eac0d56fe3eb8405feb2cca8ba2a5b1265e",
    "annotation": "f1f4ec027ecf0fe5d6ccba754626c80e35b5c1954eba06283c80791ef4206966",
    "encoded_frame": "ad2ae4f837501ad97a7249fd7d9999302f79648aa8c97454c5c5563f2cd39ec3",
}


def describe(data):
    return {"bytes": len(data), "sha256": sha256(data).hexdigest()}


def record_baseline(role, name, data):
    record = {"file": name, **describe(data)}
    if record["sha256"] != BASELINE_HASHES[role]:
        raise ValueError(f"{role} ({name}) differs from the saved INT8 baseline: {record['sha256']}")
    return record


def publish(output, files):
    if output.is_dir():
        for name, content in files.items():
            path = output / name
            if not path.is_file() or path.read_bytes() != content:
                raise ValueError(f"Existing input bundle differs at {path}. Use a new run directory.")
        return "Already prepared and verified"

    with TemporaryDirectory(prefix="prepare-", dir=output.parent) as temp:
        bundle = Path(temp) / "inputs"
        bundle.mkdir()
        for name, content in files.items():
            (bundle / name).write_bytes(content)
        bundle.rename(output)
    return "Prepared"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--workspace", type=Path, default=Path("F:/DEV/FINN-Replay"))
    parser.add_argument("--run-dir", type=Path, required=True, help="Existing run directory")
    parser.add_argument("--reference-frame", type=Path, help="Optional audit .raw for direct comparison")
    args = parser.parse_args()
    run_dir = args.run_dir.resolve(strict=True)
    config = json.loads((args.workspace / "workspace.json").read_text(encoding="utf-8-sig"))
    repo = Path(config["windows_repo"])
    dataset = repo / "data/nnUNet_raw" / DATASET
    sources = {
        "checkpoint": repo / "data/nnUNet_results" / DATASET / f"{TRAINER}__nnUNetPlans__2d/fold_0/checkpoint_best.pth",
        "precision": repo / "ILP/artifacts/S12_dense_bilinear_512_uniform_v1/layer_bits_SITES_uniform_int8.json",
        "hardware_plan": args.workspace / "baseline/layer_bits_folding_S12_512_bilin_int8_maxfps_pairs.json",
        "image": dataset / "imagesTs" / f"{CASE}_0000.png",
        "annotation": dataset / "labelsTs" / f"{CASE}.png",
    }

    files = {}
    records = {}
    for role, source in sources.items():
        data = source.read_bytes()
        records[role] = {**record_baseline(role, source.name, data), "source": str(source)}
        files[source.name] = data

    sys.path.insert(0, str(repo / "deployment"))
    from img_intf.utils import preprocess

    frame = preprocess.png_to_u8(sources["image"], profile=PROFILE)
    if frame.shape != (512, 512) or frame.dtype.name != "uint8":
        raise ValueError(f"Expected a 512 x 512 uint8 frame, got {frame.shape} {frame.dtype}")
    encoded = frame.tobytes(order="C")
    frame_name = f"{CASE}_input.raw"
    records["encoded_frame"] = record_baseline("encoded_frame", frame_name, encoded)
    if args.reference_frame is not None and encoded != args.reference_frame.read_bytes():
        raise ValueError(f"Encoded bytes differ from {args.reference_frame}")

    scale, q_min, q_max = preprocess.load_profile(PROFILE)
    encoder_file = Path(preprocess.__file__)
    manifest = {
        "dataset": DATASET,
        "split": "test",
        "case": CASE,
        "encoding": {
            "profile": PROFILE,
            "scale": scale,
            "signed_range": [q_min, q_max],
            "unsigned_offset": preprocess.U8_OFFSET,
            "shape": list(frame.shape),
            "dtype": frame.dtype.name,
            "order": "row-major",
            "encoder": {"source": str(encoder_file), **describe(encoder_file.read_bytes())},
            "profiles": {"source": str(preprocess.PROFILES_JSON), **describe(preprocess.PROFILES_JSON.read_bytes())},
        },
        "files": records,
    }
    files[frame_name] = encoded
    files["manifest.json"] = (json.dumps(manifest, indent=2) + "\n").encode("utf-8")
    output = run_dir / "inputs"
    print(f"{publish(output, files)} {output}")
    print(f"{frame_name}: {len(encoded):,} bytes, SHA-256 {records['encoded_frame']['sha256']}")
    if args.reference_frame is not None:
        print(f"Byte-for-byte match with {args.reference_frame}")


if __name__ == "__main__":
    main()
