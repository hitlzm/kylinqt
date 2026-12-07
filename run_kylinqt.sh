#!/usr/bin/env bash
set -euo pipefail
script_dir="$(cd "$(dirname "$0")" && pwd)"
if [[ -x "${script_dir}/kylinqt" ]]; then
    app_dir="${script_dir}"
else
    app_dir="${KYLIN_BUILD_DIR:-${script_dir}/build-npu}"
fi
if [[ ! -x "${app_dir}/kylinqt" ]]; then
    echo "Build first: cmake -S '${script_dir}' -B '${app_dir}' -DCMAKE_BUILD_TYPE=Release -DKYLIN_USE_PHYTIUM_NPU=ON" >&2
    exit 1
fi
export LD_LIBRARY_PATH="${app_dir}/lib${LD_LIBRARY_PATH:+:${LD_LIBRARY_PATH}}"
cd "${app_dir}"
exec ./kylinqt "$@"
