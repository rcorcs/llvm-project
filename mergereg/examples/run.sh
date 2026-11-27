#!/bin/sh
set -eu

if [ "$#" -ne 2 ]; then
    echo "Usage: sh examples/run.sh <mergereg binary> <output directory>" >&2
    exit 2
fi

merge=$1
out=$2
examples=$(CDPATH='' cd -- "$(dirname -- "$0")" && pwd)
llvm_bin=${LLVM_BIN:-$(llvm-config --bindir)}
clang=$llvm_bin/clang
opt=$llvm_bin/opt
lli=$llvm_bin/lli
target=$("$clang" -print-target-triple)

mkdir -p "$out"
printf 'Target: %s\n' "$target"

count_steps() {
    awk '/[[:space:]]call[[:space:]].*@step\(/ { count++ } END { print count + 0 }' "$1"
}

compare() {
    input=$1
    output=$2
    report=$3
    "$opt" -passes=verify -disable-output "$input"
    "$opt" -passes=verify -disable-output "$output"
    : > "$report"
    set --
    for count in 0 1 2 3 4 5 6 7; do
        original=$("$lli" "$input" "$@")
        merged=$("$lli" "$output" "$@")
        if [ "$original" != "$merged" ]; then
            printf '%s changed with %s extra arguments\n' "$output" "$count" >&2
            exit 1
        fi
        printf '%s\t%s\n' "$count" "$original" >> "$report"
        set -- "$@" "$count"
    done
}

run_case() {
    name=$1
    source=$2
    left=$3
    right=$4
    work=$out/$name
    mkdir -p "$work"

    input=$work/input.ll
    case "$source" in
        *.c) "$clang" -O1 -fno-discard-value-names -S -emit-llvm "$source" -o "$input" ;;
        *.ll) cp "$source" "$input" ;;
    esac

    gated=$work/gated.ll
    inspected=$gated
    "$merge" "$input" --left="$left" --right="$right" --size-target="$target" \
        -o "$gated" 2>"$work/gated.log"

    printf '\n%s (%s and %s)\n' "$name" "$left" "$right"
    cat "$work/gated.log"
    if ! grep -q '^mergereg: merged' "$work/gated.log"; then
        "$opt" -S "$input" -o "$work/canonical-input.ll"
        cmp "$work/canonical-input.ll" "$gated"
        inspected=$work/forced.ll
        "$merge" "$input" --left="$left" --right="$right" --size-target="$target" \
            --force -o "$inspected" 2>"$work/forced.log"
        grep -q '^mergereg: merged' "$work/forced.log"
        printf 'Forced inspection: '
        cat "$work/forced.log"
    fi

    calls_before=$(count_steps "$input")
    calls_after=$(count_steps "$inspected")
    if [ "$calls_after" -ge "$calls_before" ]; then
        echo "$name did not share any step calls" >&2
        exit 1
    fi
    compare "$input" "$inspected" "$work/outputs.tsv"
    printf 'Static @step call sites: %s -> %s\n' "$calls_before" "$calls_after"
    printf 'Matching output for 8 inputs. Two extra arguments: %s\n' \
        "$(awk -F '\t' '$1 == 2 { print $2 }' "$work/outputs.tsv")"
}

run_case whole-functions "$examples/c/whole-functions.c" encode decode
run_case branch-arms "$examples/c/branch-arms.c" branch_arms:if.then branch_arms:if.else
run_case sequential "$examples/c/sequential.c" sequential:if.then sequential:if.then3
run_case loop-regions "$examples/llvm/loop-regions.ll" left:head,body right:head,body
run_case multiple-entries "$examples/llvm/multiple-entries.ll" routes:pre_a,a routes:pre_b,b
run_case mixed-granularity "$examples/llvm/mixed-granularity.ll" small larger:body
