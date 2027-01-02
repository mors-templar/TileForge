#!/usr/bin/env bash
set -euo pipefail

app=${1:-./build/tileforge}
work=$(mktemp -d)
common=(--seed 42 --grid 12x8 --tile-size 256)
printf 'Demo files: %s\n' "$work"

for policy in fcfs sjf; do
  "$app" render --seed 42 --grid 8x8 --tile-size 16 --workers 1 --policy "$policy" \
    --run-dir "$work/order-$policy" >"$work/order-$policy.log"
  printf '\nFirst six dispatches under %s\n' "$policy"
  awk '/TileDispatched/ && ++n <= 6' "$work/order-$policy.log"
done

printf '\nPress s to start, k to kill a busy worker, then q to stop after seeing the replacement.\n'
read -r -p 'Press Enter to open the dashboard. '
"$app" dashboard "${common[@]}" --run-dir "$work/resume" --out "$work/resumed.ppm"

"$app" render "${common[@]}" --run-dir "$work/resume" --out "$work/resumed.ppm" >"$work/resume.log"
"$app" render "${common[@]}" --run-dir "$work/clean" --out "$work/clean.ppm" >"$work/clean.log"
grep -c TileRecovered "$work/resume.log" || true
cmp "$work/resumed.ppm" "$work/clean.ppm"
printf 'The resumed and clean images match byte for byte.\n'
