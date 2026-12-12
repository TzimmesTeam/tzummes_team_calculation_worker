#!/usr/bin/env bash
set -euo pipefail

build_dir=${1:-build}
if [[ ! -s "$build_dir/compile_commands.json" ]]; then
  echo "Configure the full build with -DCMAKE_EXPORT_COMPILE_COMMANDS=ON first" >&2
  exit 1
fi

clang-tidy --verify-config
sources=(src tests)
if [[ -d tools ]]; then sources+=(tools); fi
find "${sources[@]}" -name '*.cpp' -print0 |
  xargs -0 -r -n1 -P "${LINT_JOBS:-2}" clang-tidy --quiet -p "$build_dir"
