"""Send the prepared Ours-S frame and save the ZCU106 collector's class map."""
import argparse
import hashlib
import json
import sys
import time
from pathlib import Path

import numpy as np
from PIL import Image

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from deployment.img_intf.interfaces.collect_split import run_split_benchmark


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--ip", required=True)
    parser.add_argument("--port", type=int, default=7)
    parser.add_argument("--frame", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()

    size = 512
    frame = args.frame.read_bytes()
    if len(frame) != size * size:
        parser.error("Expected one 512 x 512 UINT8 raw frame")
    if args.out.exists():
        parser.error(f"Output directory already exists: {args.out}")

    start = time.perf_counter()
    result = run_split_benchmark(
        args.ip, args.port, [frame], repeats=1, width=size, height=size,
        latency_warmup=0, latency_images=1, latency_repeats=1,
    )
    elapsed = time.perf_counter() - start
    (mask,) = result["outputs"]
    pixels = np.frombuffer(mask, dtype=np.uint8)
    if pixels.size != size * size or np.any(pixels > 4):
        raise ValueError("The collector did not return a 512 x 512 class map with labels 0 through 4")
    args.out.mkdir(parents=True)
    (args.out / "mask.raw").write_bytes(mask)
    Image.fromarray(pixels.reshape(size, size)).save(args.out / "mask.png")
    report = {
        "endpoint": f"{args.ip}:{args.port}",
        "input_sha256": hashlib.sha256(frame).hexdigest(),
        "mask_sha256": hashlib.sha256(mask).hexdigest(),
        "labels": np.unique(pixels).tolist(),
        "session_seconds": elapsed,
        "latency_ticks": result["latency_ticks"].tolist(),
        "run_ticks": result["run_ticks"].tolist(),
    }
    (args.out / "smoke.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(f"Collector smoke passed. Results: {args.out}")


if __name__ == "__main__":
    main()
