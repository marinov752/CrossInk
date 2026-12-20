#!/usr/bin/env bash
# CI entry point: builds bfpos_cli when missing, then runs every BookFusion simulator scenario.
# Expects the simulator to be built already (see README.md). Extra arguments go to e2e.py.
set -euo pipefail
repo="$(cd "$(dirname "$0")/../.." && pwd)"
bfpos_dir="${BF_E2E_BFPOS_BUILD:-$HOME/build-e2e-bfpos}"
export BF_E2E_BFPOS="${BF_E2E_BFPOS:-$bfpos_dir/bfpos_cli}"
if [ ! -x "$BF_E2E_BFPOS" ]; then
  cmake -S "$repo/test/bookfusion_position" -B "$bfpos_dir" -G Ninja >/dev/null
  cmake --build "$bfpos_dir" --target bfpos_cli >/dev/null
fi
unshare -rmn true || {
  echo "unprivileged user namespaces are unavailable (see README.md, Prerequisites)" >&2
  exit 2
}
exec python3 "$repo/test/bookfusion_e2e/e2e.py" "$@"
