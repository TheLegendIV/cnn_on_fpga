#!/usr/bin/env bash
set -eo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: run_vivado_implementation.sh <assembly-directory> <jobs>" >&2
    exit 2
fi

work=$1
jobs=$2
source /tools/Xilinx/Vivado/2022.2/settings64.sh
cd "$work"
exec vivado -mode batch -nojournal -log "$work/implementation.log" \
    -source "$work/implement_zcu106.tcl" \
    -tclargs "$work/ours_s_zcu106/ours_s_zcu106.xpr" "$work/export" "$jobs"
