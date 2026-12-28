#!/usr/bin/env bash
# Fuzzes one target for a while with workers that share a corpus, then
# merges the corpus down. Inputs that failed land in the output directory.
# Exits 1 if one crashed, leaked or hit undefined behavior, 2 if one only
# ran out of memory or time, 3 if fuzzing could not run, 0 otherwise.
#
#   ci/fuzz.sh <build dir> <target> <seconds> <corpus dir> <output dir>
#              [workers]
set -Eeuo pipefail
trap 'echo "fuzz.sh failed at line $LINENO" >&2; exit 3' ERR

if [ $# -lt 5 ]; then
  sed -n '7,8p' "$0" >&2
  exit 64
fi
build=$(realpath "$1")
target=$2
seconds=$3
workers=${6:-2}
source=$(cd "$(dirname "$0")/.." && pwd)
fuzzer=$build/fuzz_$target
if [ ! -x "$fuzzer" ]; then
  echo "no fuzzer at $fuzzer" >&2
  exit 64
fi
mkdir -p "$4" "$5"
corpus=$(realpath "$4")
out=$(realpath "$5")

# Each worker may take this much; the machine must hold all of them.
limits=(-rss_limit_mb=1500 -malloc_limit_mb=400 -timeout=60)
case $target in
lexer | reader) options=(-dict="$source/fuzz/scheme.dict" -max_len=4096) ;;
number) options=(-max_len=256) ;;
eval) options=(-len_control=0 -max_len=4096) ;;
api) options=(-len_control=0 -max_len=256) ;;
json) options=(-dict="$source/fuzz/json.dict" -max_len=4096) ;;
hash) options=(-max_len=512) ;;
*)
  echo "unknown target: $target" >&2
  exit 64
  ;;
esac
export UBSAN_OPTIONS=halt_on_error=1:print_stacktrace=1

# The programs of the tests start an empty corpus of text.
if [ -z "$(ls -A "$corpus")" ] && [[ $target == lexer || $target == reader ]]
then
  find "$source/tests/programs" -name '*.scm' | while read -r file; do
    cp "$file" "$corpus/$(sha1sum <"$file" | cut -c1-40)"
  done
fi

failures() {
  find "$out" -maxdepth 1 -name "$target-$1-*" | wc -l
}

# A worker that stops at a failing input starts over for the time left. It
# gives up when the input was found before, as an input of the corpus that
# fails again does, and marks a run that ended with none.
worker() {
  local log=$out/$target-$1.log run=$out/$target-$1.run pid= status left unit
  trap '[ -z "$pid" ] || kill "$pid" 2>/dev/null; exit 143' TERM
  : >"$log"
  while left=$((end - $(date +%s))) && [ "$left" -gt 10 ]; do
    "$fuzzer" "${options[@]}" "${limits[@]}" -max_total_time="$left" \
      -artifact_prefix="$out/$target-" -print_final_stats=1 "$corpus" \
      >"$run" 2>&1 &
    pid=$!
    status=0
    wait "$pid" || status=$?
    pid=
    cat "$run" >>"$log"
    [ "$status" -ne 0 ] || break
    unit=$(sed -n 's/.*Test unit written to \(.*\)$/\1/p' "$run" | tail -n 1)
    if [ -z "$unit" ]; then
      echo "fuzz_$target ended with $status and no input" >>"$log"
      touch "$out/$target-norun-$1"
      break
    fi
    if grep -qxF "$unit" "$out/$target-$1.units" 2>/dev/null; then
      break
    fi
    echo "$unit" >>"$out/$target-$1.units"
  done
  rm -f "$run"
}

end=$(($(date +%s) + seconds))
trap 'exit 143' TERM INT
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
for n in $(seq "$workers"); do
  worker "$n" &
done
wait

# The units the workers ran, which must be some.
executed=$(cat "$out/$target"-[0-9]*.log |
  sed -n 's/^stat::number_of_executed_units: *//p' |
  awk '{ n += $1 } END { print n + 0 }')

# Keeps only inputs that add coverage. The corpus stays as it was if the
# merge fails, finds an input that fails, or would leave nothing.
rm -rf "$corpus.merged" "$corpus.old"
mkdir "$corpus.merged"
merged=false
if "$fuzzer" "${options[@]}" "${limits[@]}" -merge=1 \
  -artifact_prefix="$out/$target-" "$corpus.merged" "$corpus" \
  >"$out/$target-merge.log" 2>&1; then
  merged=true
fi
crashes=$(($(failures crash) + $(failures leak)))
stalls=$(($(failures oom) + $(failures timeout)))
if $merged && [ "$crashes" -eq 0 ] &&
  { [ -n "$(ls -A "$corpus.merged")" ] || [ -z "$(ls -A "$corpus")" ]; }
then
  mv "$corpus" "$corpus.old"
  mv "$corpus.merged" "$corpus"
  rm -rf "$corpus.old"
else
  rm -rf "$corpus.merged"
fi

echo "fuzz_$target: $executed runs, $(ls "$corpus" | wc -l) inputs," \
  "$crashes crashed or leaked, $stalls ran out of memory or time"
find "$out" -maxdepth 1 \( -name "$target-crash-*" -o -name "$target-leak-*" \
  -o -name "$target-oom-*" -o -name "$target-timeout-*" \) -printf '  %f\n'
if [ "$crashes" -gt 0 ]; then
  exit 1
elif [ "$(failures norun)" -gt 0 ] || [ "$executed" -eq 0 ]; then
  echo "fuzz_$target could not run, see its logs" >&2
  exit 3
elif [ "$stalls" -gt 0 ]; then
  exit 2
fi
