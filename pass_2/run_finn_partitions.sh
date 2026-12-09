#!/usr/bin/env bash
set -eo pipefail

if [[ $# != 6 ]]; then
    echo "Usage: run_finn_partitions.sh <work-dir> <onnx> <conv-order> <folding-plan> <reference-npz> <workers>" >&2
    exit 2
fi

work=$1
model=$2
order=$3
plan=$4
reference=$5
workers=$6
tools="$work/tools"
partitions="$work/partitions"
export HOME=/tmp/home_dir
unset VERILATOR_ROOT INITIAL_POOL_ROUTE

if [[ ! -x "$tools/verilator/verilator/bin/verilator" ]]; then
    mkdir -p "$tools"
    python3 -m pip download --only-binary=:all: --no-deps --dest "$tools" verilator==5.48.0
    wheel="$tools/verilator-5.48.0-py3-none-manylinux_2_17_x86_64.manylinux2014_x86_64.whl"
    printf '%s  %s\n' 37c4baba6a268f6e0a15b4917dbbc45dcf23ddea1498d059f8259a34072ac427 "$wheel" | sha256sum -c
    python3 -m pip install --no-deps --target "$tools/verilator" "$wheel"
fi
export VERILATOR_BIN="$work/verilator.pl"
chmod +x "$VERILATOR_BIN"
perl "$VERILATOR_BIN" --version
source /tools/Xilinx/Vivado/2022.2/settings64.sh
source /tools/Xilinx/Vitis_HLS/2022.2/settings64.sh

python3 -B "$work/verify_export.py" --ref "$reference" --onnx "qonnx_export=$model" --n 1
test ! -e "$partitions"

build_partitions() {
    local route=$1 role=$2
    shift 2
    local preamble="$work/preamble-$role"
    local output="$work/output-$role"
    export FINN_BUILD_DIR="$work/build-$role"
    mkdir -p "$FINN_BUILD_DIR"
    if [[ ! -f "$output/replay-verified" ]]; then
        if [[ ! -f "$preamble/replay-verified" ]]; then
            INITIAL_POOL_ROUTE="$route" python3 -B -u "$work/finn_s12_preamble.py" "${model%.onnx}" \
                --tag "$role" --output-dir "$preamble" --conv-order "$order" --folding-json "$plan"
            touch "$preamble/replay-verified"
        fi
        python3 -B -u "$work/finn_s12_build.py" "$preamble" --tag "$role" \
            --conv-order "$order" --folding-json "$plan" --partitions "$@" --probe \
            --max-workers "$workers" --build-dir "$FINN_BUILD_DIR" --output-dir "$output"
        python3 -B - "$output/report" "$@" <<'PY'
import json
import sys
from pathlib import Path

reports = Path(sys.argv[1])
for part in sys.argv[2:]:
    rtl = json.loads((reports / f"rtlsim_partition_{part}.json").read_bytes())
    json.loads((reports / f"ooc_synth_partition_{part}.json").read_bytes())
    if rtl.get("deadlock") is not False or not rtl.get("N_OUT_TXNS") or rtl["N_OUT_TXNS"] != rtl.get("expected_out_txns"):
        raise SystemExit(f"Partition {part} did not complete RTL simulation")
    print(f"Partition {part} verified in {rtl['cycles']} cycles")
PY
        touch "$output/replay-verified"
    fi
}

# Archived plans predate the pool implementation field. Reproduce their
# historical InferPool partition 0 and stitched partitions 1 through 7.
pool_impl=$(python3 -B -c 'import json, sys; print(json.load(open(sys.argv[1])).get("per_layer", {}).get("initial.pool", {}).get("pool_impl", ""))' "$plan")
if [[ -z "$pool_impl" ]]; then
    build_partitions infer_pool p0 0
    build_partitions '' p1-p7 1 2 3 4 5 6 7
    p0_build="$work/build-p0"
    remaining_build="$work/build-p1-p7"
    golden_preamble="$work/preamble-p1-p7"
else
    build_partitions '' all 0 1 2 3 4 5 6 7
    p0_build="$work/build-all"
    remaining_build="$p0_build"
    golden_preamble="$work/preamble-all"
fi

assembled="$work/verified-ip"
mkdir -p "$assembled"
ln -sfn "$p0_build/GenericPartition_0" "$assembled/GenericPartition_0"
for index in {1..7}; do
    ln -sfn "$remaining_build/GenericPartition_$index" "$assembled/GenericPartition_$index"
done
for index in {0..7}; do
    test -d "$assembled/GenericPartition_$index"
done

python3 -B -u "$work/golden_per_partition.py" --preamble "$golden_preamble" --build-tmp "$assembled" \
    --ref "$reference" --cases 0 --partitions 0-7 --jobs "$workers" --min-agreement 1.0 --out "$work/golden"
mv "$assembled" "$partitions"
printf 'Vivado partition root: %s\n' "$partitions"
