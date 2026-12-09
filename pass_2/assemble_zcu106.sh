#!/usr/bin/env bash
set -eo pipefail

if [[ $# != 2 ]]; then
    echo "Usage: assemble_zcu106.sh <assembly-directory> <partition-root>" >&2
    exit 2
fi

work=$1
partitions=$2
test ! -e "$work/template"
test ! -e "$work/ours_s_zcu106"
mkdir "$work/template"
tar -xzf "$work/zcu106_shell.tar.gz" -C "$work/template"
source /tools/Xilinx/Vivado/2022.2/settings64.sh
cd "$work"
exec vivado -mode batch -nojournal -log "$work/assemble.log" \
    -source "$work/assemble_zcu106.tcl" \
    -tclargs "$work/template/s12_512_bilin_int8.xpr" "$work/ours_s_zcu106" "$partitions"
