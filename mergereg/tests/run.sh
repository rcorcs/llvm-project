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
