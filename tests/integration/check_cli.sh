#!/usr/bin/env bash
set -euo pipefail

app=$1
tmp=$(mktemp -d)
child=
cleanup() {
  if [[ -n $child ]]; then
    kill -TERM "$child" 2>/dev/null || true
    wait "$child" 2>/dev/null || true
  fi
  rm -rf -- "$tmp"
}
trap cleanup EXIT

check_bad_input() {
  local status=0
  "$app" "$@" >"$tmp/bad.log" 2>&1 || status=$?
  [[ $status == 2 ]]
}
check_bad_input render --workers 0
check_bad_input render --seed -1
check_bad_input render --grid 2x
check_bad_input render --out
check_bad_input bench --workers 1,1
check_bad_input bench --policies fcfs,

for policy in fcfs sjf priority; do
  for workers in 1 2 4; do
    "$app" render --seed 42 --grid 3x2 --tile-size 16 --policy "$policy" --workers "$workers" \
      --run-dir "$tmp/$policy-$workers" --out "$tmp/$policy-$workers.ppm" >"$tmp/render.log"
    cmp "$tmp/fcfs-1.ppm" "$tmp/$policy-$workers.ppm"
  done
done

"$app" render --seed 42 --grid 8x6 --tile-size 128 --workers 1 \
  --run-dir "$tmp/resume" --out "$tmp/resumed.ppm" >"$tmp/stopped.log" &
child=$!
until grep -q TilePublished "$tmp/stopped.log"; do
  kill -0 "$child"
  sleep 0.01
done
kill -INT "$child"
status=0
wait "$child" || status=$?
child=
[[ $status == 130 ]]
grep -q RunStopped "$tmp/stopped.log"
[[ ! -e $tmp/resumed.ppm ]]

"$app" render --seed 42 --grid 8x6 --tile-size 128 --workers 4 \
  --run-dir "$tmp/resume" --out "$tmp/resumed.ppm" >"$tmp/resumed.log"
grep -q TileRecovered "$tmp/resumed.log"
"$app" render --seed 42 --grid 8x6 --tile-size 128 --workers 4 \
  --run-dir "$tmp/clean" --out "$tmp/clean.ppm" >"$tmp/clean.log"
cmp "$tmp/resumed.ppm" "$tmp/clean.ppm"

"$app" bench --grid 3x2 --tile-size 16 --workers 1,2,4 --policies fcfs,sjf,priority \
  --repeats 2 --out-dir "$tmp/bench"
[[ $(wc -l < "$tmp/bench/runs.csv") == 19 ]]
[[ $(wc -l < "$tmp/bench/summary.csv") == 10 ]]
grep -q '^priority,4,2,6,0,' "$tmp/bench/summary.csv"
