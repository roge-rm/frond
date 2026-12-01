#!/bin/bash
# Runs ccache with the checkout and scratch folder written as paths relative to the real build
# folder, so the same source gives the same cache key in every checkout.
# Usage: ccache-launch.sh REPO_ROOT SCRATCH_DIR BUILD_DIR ccache [args...]
# SCRATCH_DIR is the real folder holding the build folder and a "src" link to REPO_ROOT.
repo=$1
scratch=$2
build=$3
shift 3
rel=$(realpath --relative-to="$(pwd -P)" "$scratch")
args=()
keep=0
for a in "$@"; do
    if [ $keep = 1 ]; then
        keep=0
    elif [[ $a == -o || $a == -MF || $a == -MT ]]; then
        keep=1
    else
        a=${a//"$build"/.}
        a=${a//"$repo"/"$rel/src"}
        a=${a//"$scratch"/"$rel"}
    fi
    args+=("$a")
done
exec "${args[@]}"
