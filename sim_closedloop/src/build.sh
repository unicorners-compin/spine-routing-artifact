#!/usr/bin/env bash
set -euo pipefail
NS3_ROOT="${NS3_ROOT:-/opt/ns-3.43}"
src_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
cmake -S "$src_dir" -B "$src_dir/../build" -G Ninja -DNS3_ROOT="$NS3_ROOT" -DCMAKE_BUILD_TYPE=Release
cmake --build "$src_dir/../build" --parallel "${BUILD_JOBS:-4}"
