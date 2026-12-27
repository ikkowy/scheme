#!/usr/bin/env bash
# Fuzzes one target for a while with workers that share a corpus, then
# merges the corpus down. Inputs that failed land in the output directory.
# Exits 1 if one crashed or leaked, 2 if one only ran out of memory or
# time, 0 otherwise.
#
#   ci/fuzz.sh <build dir> <target> <seconds> <corpus dir> <output dir>
#              [workers]
set -euo pipefail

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
*)
  echo "unknown target: $target" >&2
  exit 64
  ;;
esac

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

# A worker that stops at a failing input starts over for the time left, but
# not on an input that fails at once again and again.
worker() {
  local log=$out/$target-$1.log start left
  : >"$log"
  while left=$((end - $(date +%s))) && [ "$left" -gt 10 ]; do
    start=$(date +%s)
    "$fuzzer" "${options[@]}" "${limits[@]}" -max_total_time="$left" \
      -artifact_prefix="$out/$target-" -print_final_stats=1 "$corpus" \
      >>"$log" 2>&1 && break
    [ $(($(date +%s) - start)) -ge 60 ] || break
  done
}

end=$(($(date +%s) + seconds))
trap 'kill $(jobs -p) 2>/dev/null || true' EXIT
for n in $(seq "$workers"); do
  worker "$n" &
done
wait

# Keeps only inputs that add coverage; the old corpus stays if that fails.
rm -rf "$corpus.merged" "$corpus.old"
mkdir "$corpus.merged"
if "$fuzzer" "${options[@]}" "${limits[@]}" -merge=1 "$corpus.merged" \
  "$corpus" >"$out/$target-merge.log" 2>&1; then
  mv "$corpus" "$corpus.old"
  mv "$corpus.merged" "$corpus"
  rm -rf "$corpus.old"
else
  rm -rf "$corpus.merged"
fi

crashes=$(($(failures crash) + $(failures leak)))
stalls=$(($(failures oom) + $(failures timeout)))
echo "fuzz_$target: $(ls "$corpus" | wc -l) inputs," \
  "$crashes crashed or leaked, $stalls ran out of memory or time"
find "$out" -maxdepth 1 \( -name "$target-crash-*" -o -name "$target-leak-*" \
  -o -name "$target-oom-*" -o -name "$target-timeout-*" \) -printf '  %f\n'
if [ "$crashes" -gt 0 ]; then
  exit 1
elif [ "$stalls" -gt 0 ]; then
  exit 2
fi
