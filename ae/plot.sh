#!/usr/bin/env bash
# Compare finished runs with the paper: a table on the terminal, and
# summary.md, summary.csv and one PDF chart per workload in $AE_RESULTS/report/.
#
#   ae/plot.sh
#
# Charts use the Python environment of `make figures`. Without it, only the
# tables are written.
set -euo pipefail
source "$(dirname "$0")/lib.sh"
load_config

python=$AE_ROOT/.venv/bin/python
if [[ -x $python ]]; then
  options=()
else
  python=python3 options=(--no-charts)
  say "no .venv; writing tables only (run 'make figures' first to get charts)"
fi
exec "$python" "$AE_DIR/report.py" --results "$AE_RESULTS" --out "$AE_RESULTS/report" "${options[@]}"
