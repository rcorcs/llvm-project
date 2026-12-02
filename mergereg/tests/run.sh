#!/bin/sh
set -eu
merge=$1
opt=$2
lli=$3
check=$4
tests=$5
out=$6
size_target=${7:-}

compare() {
    input=$1
    output=$2
    "$opt" -passes=verify -disable-output "$output"
    set --
    for x in 0 1 2 3 4 5 6 7; do
        before=$("$lli" "$input" "$@")
        after=$("$lli" "$output" "$@")
        if [ "$before" != "$after" ]; then
            echo "behavior changed in $output with $x arguments" >&2
            exit 1
        fi
        set -- "$@" "$x"
    done
}

test_regions() {
    mode=$1
    input=$tests/regions.ll
    output=$out/$mode.ll
    "$merge" "$input" --force --left="$2" --right="$3" -o "$output"
    "$check" "$input" --check-prefix="$mode" < "$output"
    compare "$input" "$output"
}

test_regions DIAMOND diamond:left diamond:right
test_regions SEQUENTIAL sequential:one sequential:two
test_regions WHOLE first second
test_regions CROSS loop_a:head,body loop_b:head,body
test_regions MIXED first loop_b:body
test_regions MULTI multi:pre_a,a multi:pre_b,b

input=$tests/regions.ll
"$merge" "$input" --left=profitable_a:0 --right=profitable_b -o "$out/profitable.ll"
"$check" "$input" --check-prefix=PROFIT < "$out/profitable.ll"
compare "$input" "$out/profitable.ll"

output=$out/rejected.ll
"$merge" "$input" --left=diamond:left --right=diamond:right -o "$output" 2>"$out/rejected.log"
"$opt" -S "$input" -o "$out/original.ll"
cmp "$out/original.ll" "$output"
grep 'no profitable matching instruction runs' "$out/rejected.log"

if [ -n "$size_target" ]; then
    "$merge" "$input" --left=profitable_a:0 --right=profitable_b \
        --size-target="$size_target" --merge-stats -o "$out/object-rejected.ll" 2>"$out/object-rejected.log"
    grep 'rejected by size model .*text bytes' "$out/object-rejected.log"
    grep '"phase":"size-estimates"' "$out/object-rejected.log" | grep -q '"generic_candidate":'
    grep '"phase":"size-estimates"' "$out/object-rejected.log" | grep -q '"target_candidate":'
    cmp "$out/original.ll" "$out/object-rejected.ll"
    "$merge" "$input" --left=profitable_a --right=profitable_b \
        --size-target="$size_target" -o "$out/object-merged.ll" 2>"$out/object-merged.log"
    grep 'merged .*text bytes' "$out/object-merged.log"
    "$check" "$input" --check-prefix=PROFIT < "$out/object-merged.ll"
    compare "$input" "$out/object-merged.ll"
fi

if "$merge" "$input" --force --left=loop_a:entry,body --right=first -o "$out/invalid.ll" 2>"$out/invalid.log"; then
    echo "disconnected blocks were incorrectly accepted" >&2
    exit 1
fi
grep 'connected and reachable' "$out/invalid.log"

if "$merge" "$input" --force --left=diamond:left --right=diamond:left -o "$out/invalid.ll" 2>"$out/invalid.log"; then
    echo "overlapping regions were incorrectly accepted" >&2
    exit 1
fi
grep 'overlap' "$out/invalid.log"

input=$tests/alignment.ll
for alignment in lcs run-aware positional; do
    output=$out/shift-$alignment.ll
    log=$out/shift-$alignment.log
    "$merge" "$input" --left=shift_a --right=shift_b --force --merge-stats \
        --alignment="$alignment" -o "$output" 2>"$log"
    compare "$input" "$output"
    grep '"phase":"block-pair"' "$log" | grep -q '"split_dispatches":'
    case "$alignment" in
        lcs) grep -q '"split_dispatches":2' "$log" ;;
        run-aware) grep -q '"split_dispatches":1' "$log" ;;
    esac

    output=$out/operands-$alignment.ll
    log=$out/operands-$alignment.log
    "$merge" "$input" --left=operand_a --right=operand_b --force --merge-stats \
        --alignment="$alignment" -o "$output" 2>"$log"
    compare "$input" "$output"
    grep -q '"operand_selects":2' "$log"
    grep -q '"phase":"cleanup"' "$log"
done

input=$tests/minmax.ll
output=$out/minmax.ll
"$merge" "$input" --left=hinted --right=unhinted --force -o "$output"
"$check" "$input" --check-prefix=MINMAX < "$output"
compare "$input" "$output"
for intrinsic in smin.i32 smax.i32 umin.i32 umax.i32 smin.v2i32 fmuladd.f64 fma.f64; do
    test "$(grep -F " @llvm.$intrinsic(" "$output" | grep -c 'call ')" -eq 1
done

input=$tests/loop-latch.ll
output=$out/loop-latch.ll
log=$out/loop-latch.log
"$merge" "$input" --left=left:loop --right=right:loop --force --merge-stats \
    --share-loop-latch -o "$output" 2>"$log"
compare "$input" "$output"
grep -q '"shared_latches":1' "$log"
grep -q '"paired_loop_carried_values":2' "$log"
grep -q '"loop_carried_phis":3' "$log"
"$check" "$input" --check-prefix=LATCH < "$output"

output=$out/loop-latch-short-runs.ll
log=$out/loop-latch-short-runs.log
"$merge" "$input" --left=left:loop --right=right:loop --merge-stats \
    --share-loop-latch -o "$output" 2>"$log"
compare "$input" "$output"
grep -q '"shared_latches":1' "$log"
grep -q '"shared":5' "$log"
grep -q '^mergereg: rejected by size model' "$log"
"$opt" -S "$input" -o "$out/loop-latch-original.ll"
cmp "$out/loop-latch-original.ll" "$output"

output=$out/loop-latch-inplace.ll
log=$out/loop-latch-inplace.log
"$merge" "$input" --left=predictor:odd.loop --right=predictor:even.loop \
    --force --merge-stats --share-loop-latch -o "$output" 2>"$log"
compare "$input" "$output"
grep -q '"placement":"in-place"' "$log"
grep -q '"paired_loop_carried_values":2' "$log"
"$check" "$input" --check-prefix=INPLACE < "$output"

output=$out/loop-latch-entry-runs.ll
log=$out/loop-latch-entry-runs.log
"$merge" "$input" --left=predictor:odd.preheader,odd.loop \
    --right=predictor:even.preheader,even.loop --merge-stats --share-loop-latch \
    -o "$output" 2>"$log"
compare "$input" "$output"
grep -q '"left_block":"odd.preheader".*"shared":1' "$log"
grep -Eq '^mergereg: (merged|rejected by size model) \(' "$log"

input=$tests/regions.ll
watch=$out/rank-watch.json
cat > "$watch" <<'JSON'
[
  {"id":"whole","left":"profitable_b","right":"profitable_a"},
  {"id":"numeric-block","left":"profitable_a:0","right":"profitable_b"},
  {"id":"missing-boundary","left":"loop_a:head,body","right":"first"},
  {"id":"overlap","left":"diamond:left","right":"diamond:left"}
]
JSON
for index in shingle minhash; do
    ranked=$out/rank-$index.jsonl
    "$merge" "$input" --rank-candidates="$index" --rank-max-blocks=1 \
        --rank-limit=128 --rank-neighbors=32 --rank-watch="$watch" -o "$ranked"
    grep '"id":"whole"' "$ranked" | grep -q '"stage":"found"'
    grep '"id":"numeric-block"' "$ranked" | grep -q '"left_enumerated":true'
    grep '"id":"missing-boundary"' "$ranked" | grep -q '"stage":"boundary-miss"'
    grep '"id":"overlap"' "$ranked" | grep -q '"stage":"ineligible"'
    sed '/"kind":"watch"/d' "$ranked" > "$out/rank-filtered.jsonl"
    "$merge" "$input" --rank-candidates="$index" --rank-max-blocks=1 \
        --rank-limit=128 --rank-neighbors=32 -o "$out/rank-unwatched.jsonl"
    cmp "$out/rank-filtered.jsonl" "$out/rank-unwatched.jsonl"
    "$merge" "$input" --rank-candidates="$index" --rank-family-cap=1 \
        --rank-family-scope=windows --rank-align-budget=16 --rank-limit=8 \
        -o "$out/rank-capped.jsonl"
    grep '"kind":"summary"' "$out/rank-capped.jsonl" | grep -q '"aligned":16'
    count=$(grep -c '"kind":"candidate"' "$out/rank-capped.jsonl")
    test "$count" -gt 0
    test "$count" -le 8
    "$merge" "$input" --rank-candidates="$index" --rank-cost-aware \
        --rank-align-budget=16 --rank-limit=8 -o "$out/rank-cost-aware.jsonl"
    grep '"kind":"summary"' "$out/rank-cost-aware.jsonl" | grep -q '"aligned":16'
    count=$(grep -c '"kind":"candidate"' "$out/rank-cost-aware.jsonl")
    test "$count" -gt 0
    test "$count" -le 8
done

cp "$input" "$out/rank-source.ll"
if "$merge" "$out/rank-source.ll" --rank-candidates=shingle \
    -o "$out/rank-source.ll" 2>"$out/rank-rejected.log"; then
    echo "ranker allowed overwriting its input" >&2
    exit 1
fi
cmp "$input" "$out/rank-source.ll"
