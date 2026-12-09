#!/usr/bin/env bash
# Run in the WSL distribution that owns the Linux Xilinx installation.
set -euo pipefail

setup_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)
container_root=/home/thelegendiv/finn
upstream=https://github.com/Xilinx/finn.git
base=39f0c9a6b7675f62d47390fbf9a591707bcbac9b
alpha=38c42bf95abbdad493db0b0f5053060074698908
backport=a75d710307904607cb94b2f61a29604cb33cc6b9
head=f1dba9747b746acd56ac5644ec82a62ffadf1739
image=sha256:a2e6dc646dc84dae54f6e1c8bc28328c0cc425dca7a56077a42a27f9d10c03d1
tools=/tools/Xilinx
declare -A revisions=(
    [qonnx]=fd61cfeebbdaba351abf7e9d54cd785d7776fa4f
    [brevitas]=84f42259ec869eb151af4cb8a8b23ad925f493db
    [pyverilator]=ce0a08c20cb8c1d1e84181d6f392390f846adbd1
    [finn-hlslib]=16e5847a5e3ef76cffe84c8fad2f010d593457d3
    [finn-experimental]=0724be21111a21f0d81a072fccc1c446e053f851
)
declare -A remotes=(
    [qonnx]=https://github.com/fastmachinelearning/qonnx.git
    [brevitas]=https://github.com/Xilinx/brevitas.git
    [pyverilator]=https://github.com/maltanar/pyverilator.git
    [finn-hlslib]=https://github.com/Xilinx/finn-hlslib.git
    [finn-experimental]=https://github.com/Xilinx/finn-experimental.git
)

fail() { echo "$*" >&2; exit 1; }

verify() {
    local name=$1 dep actual
    actual=$(docker inspect --format '{{.Image}}' "$name")
    [[ $actual == "$image" ]] || fail "Unexpected FINN image in $name: $actual"
    actual=$(docker exec "$name" git -C "$container_root" rev-parse HEAD)
    [[ $actual == "$head" ]] || fail "Unexpected FINN revision in $name: $actual"
    docker exec -i "$name" git -C "$container_root" apply --reverse --check - < "$setup_dir/finn-local.patch"
    for dep in qonnx brevitas pyverilator finn-hlslib finn-experimental; do
        actual=$(docker exec "$name" git -C "$container_root/deps/$dep" rev-parse HEAD)
        [[ $actual == "${revisions[$dep]}" ]] || fail "Unexpected $dep revision: $actual"
    done
    docker exec "$name" test -x "$tools/Vivado/2022.2/bin/vivado"
    docker exec "$name" test -x "$tools/Vitis_HLS/2022.2/bin/vitis_hls"
    docker exec -e HOME=/tmp/home_dir "$name" python3 -c \
        'import finn.builder.build_dataflow_steps, qonnx, brevitas, pyverilator; print("FINN, QONNX, Brevitas and PyVerilator loaded")'
    printf 'FINN %s, image %s, Vivado and Vitis HLS 2022.2 verified in %s\n' "$head" "$image" "$name"
}

if [[ ${1:-} == verify && $# == 2 ]]; then
    verify "$2"
    exit
fi
[[ ${1:-} == create && ( $# == 3 || $# == 4 ) ]] || fail \
    "Usage: $0 verify <container> | create <new-container> <new-absolute-linux-checkout> [existing-FINN-checkout]"

name=$2
checkout=$3
reference=${4:-}
[[ $checkout == /* && ! -e $checkout ]] || fail "Choose a new absolute Linux checkout: $checkout"
if docker container inspect "$name" >/dev/null 2>&1; then
    fail "Choose a new container name: $name already exists."
fi
docker image inspect "$image" >/dev/null || fail "Load the recovered FINN Docker image $image before creating the container."
test -r "$tools/Vivado/2022.2/settings64.sh"
test -r "$tools/Vitis_HLS/2022.2/settings64.sh"

git init -q "$checkout"
git -C "$checkout" remote add origin "$upstream"
git -C "$checkout" fetch --no-tags --depth=1 "${reference:-$upstream}" "$base"
git -C "$checkout" checkout -q --detach "$base"
if [[ -n $reference ]]; then
    git -C "$checkout" fetch --no-tags --depth=1 "$reference" "$alpha"
else
    git -C "$checkout" fetch --no-tags --depth=1 origin refs/tags/v1.0.0-alpha
fi
[[ $(git -C "$checkout" rev-parse FETCH_HEAD) == "$alpha" ]] || fail 'The FINN alpha release does not match PR #1687.'
git -C "$checkout" update-ref refs/ours-s/finn-alpha "$alpha"
git -C "$checkout" bundle verify "$setup_dir/finn-rtl.bundle"
git -C "$checkout" fetch "$setup_dir/finn-rtl.bundle" refs/heads/main
[[ $(git -C "$checkout" rev-parse FETCH_HEAD) == "$head" ]] || fail 'The saved FINN commits do not match the recovered checkout.'
git -C "$checkout" checkout -q --detach "$head"
rtl=finn-rtllib/mvu/mvu_vvu_axi.sv
[[ $(git -C "$checkout" rev-parse "$alpha:$rtl") == "$(git -C "$checkout" rev-parse "$backport:$rtl")" ]] || \
    fail "Source file mismatch for the backported $rtl"
git -C "$checkout" apply "$setup_dir/finn-local.patch"

for dep in qonnx brevitas pyverilator finn-hlslib finn-experimental; do
    dep_checkout="$checkout/deps/$dep"
    git init -q "$dep_checkout"
    git -C "$dep_checkout" remote add origin "${remotes[$dep]}"
    source=${remotes[$dep]}
    if [[ -n $reference ]]; then
        source="$reference/deps/$dep"
    fi
    git -C "$dep_checkout" fetch --no-tags --depth=1 "$source" "${revisions[$dep]}"
    git -C "$dep_checkout" checkout -q --detach "${revisions[$dep]}"
done

mkdir -p "$checkout/notebooks/enet/finn_build_tmp"
license_args=()
for license_var in XILINXD_LICENSE_FILE LM_LICENSE_FILE; do
    if [[ -v $license_var ]]; then
        license_args+=(--env "$license_var")
    fi
done

docker run -d --init --pull never --name "$name" --user "$(id -u):$(id -g)" \
    --mount "type=bind,source=$checkout,target=$container_root" \
    --mount "type=bind,source=$tools,target=$tools,readonly" \
    --workdir "$container_root" \
    -e HOME=/tmp/home_dir -e "FINN_ROOT=$container_root" \
    -e "FINN_BUILD_DIR=$container_root/notebooks/enet/finn_build_tmp" \
    -e "VIVADO_PATH=$tools/Vivado/2022.2" -e "XILINX_VIVADO=$tools/Vivado/2022.2" \
    -e "HLS_PATH=$tools/Vitis_HLS/2022.2" \
    "${license_args[@]}" \
    "$image" sleep infinity

# Give the FINN entrypoint time to finish its editable package installs.
for _ in {1..120}; do
    state=$(docker inspect --format '{{.State.Status}}' "$name")
    [[ $state == running ]] || fail "FINN stopped during setup. Read: docker logs $name"
    if docker top "$name" -eo pid,args | awk 'NR > 1 && $2 == "sleep" && $3 == "infinity" { found=1 } END { exit !found }'; then
        verify "$name"
        exit
    fi
    sleep 5
done
fail "FINN setup is still installing packages. Read: docker logs $name"
