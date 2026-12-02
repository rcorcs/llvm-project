#!/bin/sh
set -eu

clang=$1
lld=$2
plugin=$3
size=$4
reference_enabled=${5:-0}
work=$(mktemp -d)
trap 'rm -rf "$work"' EXIT

cat > "$work/main.c" <<'C'
#include <stdio.h>
unsigned encode(unsigned);
unsigned decode(unsigned);
unsigned encode2(unsigned);
unsigned decode2(unsigned);
unsigned trace;
int main(int argc, char **argv) {
  (void)argv;
  unsigned a = encode((unsigned)argc);
  unsigned b = decode((unsigned)argc);
  unsigned c = encode2((unsigned)argc);
  unsigned d = decode2((unsigned)argc);
  printf("%u %u %u %u %u\n", a, b, c, d, trace);
}
C
cat > "$work/step.c" <<'C'
extern unsigned trace;
unsigned step(unsigned x, unsigned k) {
  trace = (trace << 3) ^ k;
  return x * k;
}
unsigned step2(unsigned x, unsigned k) {
  trace = (trace >> 2) ^ k;
  return x + k;
}
C
for name in encode decode; do
    factor=3
    if [ "$name" = decode ]; then
        factor=5
    fi
    cat > "$work/$name.c" <<C
extern unsigned step(unsigned, unsigned);
__attribute__((noinline))
unsigned $name(unsigned x) {
  x = step(x, $factor);
  x = step(x, 7);
  x = step(x, 11);
  x = step(x, 13);
  x = step(x, 17);
  x = step(x, 19);
  x = step(x, 23);
  x = step(x, 29);
  x = step(x, 31);
  return step(x, 37);
}
C
done
for name in encode2 decode2; do
    factor=2
    if [ "$name" = decode2 ]; then
        factor=4
    fi
    cat > "$work/$name.c" <<C
extern unsigned step2(unsigned, unsigned);
__attribute__((noinline))
unsigned $name(unsigned x) {
  x = step2(x, $factor);
  x = step2(x, 6);
  x = step2(x, 8);
  x = step2(x, 10);
  x = step2(x, 12);
  x = step2(x, 14);
  return step2(x, 16);
}
C
done

"$clang" -Os -c "$work/step.c" -o "$work/step.o"
for name in main encode decode encode2 decode2; do
    "$clang" -Os -flto=full -c "$work/$name.c" -o "$work/$name.o"
done
link() {
    output=$1
    shift
    "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 \
        "$work/main.o" "$work/encode.o" "$work/decode.o" \
        "$work/encode2.o" "$work/decode2.o" "$work/step.o" \
        "$@" -o "$work/$output"
}
link baseline
if ! MERGEREG_LTO_MODE=rank link rank -Wl,--load-pass-plugin="$plugin" \
    2>"$work/rank.log"; then
    cat "$work/rank.log" >&2
    exit 1
fi
if ! MERGEREG_LTO_MODE=apply \
    MERGEREG_LTO_BATCH_SIZE=8 \
    link apply -Wl,--load-pass-plugin="$plugin" 2>"$work/apply.log"; then
    cat "$work/apply.log" >&2
    exit 1
fi

cat "$work/rank.log" "$work/apply.log"
grep 'mergereg-lto: ' "$work/rank.log" | grep -q '"ir_trials":0'
grep 'mergereg-lto: ' "$work/rank.log" | grep -Eq '"full_clones":0[,}]'
grep -Eq '"phase":"whole-functions".*"phase":"branches".*"phase":"any-region"' "$work/rank.log"
grep 'mergereg-lto: ' "$work/apply.log" | grep -q '"committed":true'
grep -Eq '"(left|right)":"encode"' "$work/apply.log"
grep -Eq '"(left|right)":"decode"' "$work/apply.log"
grep -Eq '"(left|right)":"encode2"' "$work/apply.log"
grep -Eq '"(left|right)":"decode2"' "$work/apply.log"
grep -q '"merges":2' "$work/apply.log"
grep -Eq '"screen_trials":[1-9][0-9]*' "$work/apply.log"
grep -Eq '"cost_trials":1[^}]*"merges":2,"object_trials":0,"phase":"whole-functions"' "$work/apply.log"
grep -q '"size_gate":"tti"' "$work/apply.log"
grep -Eq '"full_clones":0[,}]' "$work/apply.log"
grep -Eq '"tti_cost_saved":[1-9][0-9]*' "$work/apply.log"
cmp "$work/baseline" "$work/rank"
cat > "$work/rejected.ll" <<'IR'
define i32 @tiny_a(i32 %x) noinline {
  %value = add i32 %x, 7
  ret i32 %value
}
define i32 @tiny_b(i32 %x) noinline {
  %value = add i32 %x, 9
  ret i32 %value
}
IR
"$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 -shared -fPIC \
    "$work/rejected.ll" -o "$work/rejected-stock.so"
MERGEREG_LTO_MODE=apply \
    "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 -shared -fPIC \
    -Wl,--load-pass-plugin="$plugin" "$work/rejected.ll" -o "$work/rejected-tti.so" \
    2>"$work/rejected.log"
grep -Eq '"screen_rejected":[1-9][0-9]*' "$work/rejected.log"
grep -q '"committed":false' "$work/rejected.log"
cmp "$work/rejected-stock.so" "$work/rejected-tti.so"
if [ "$reference_enabled" = 1 ]; then
    if ! MERGEREG_LTO_SEARCH=reference MERGEREG_LTO_END_PHASE=branches \
        link reference -Wl,--load-pass-plugin="$plugin" 2>"$work/reference.log"; then
        cat "$work/reference.log" >&2
        exit 1
    fi
    grep -q '"search":"reference"' "$work/reference.log"
    grep -Eq '"phase":"whole-functions".*"phase":"branches"' "$work/reference.log"
    if grep -q '"phase":"any-region"' "$work/reference.log"; then
        echo 'general-region search unexpectedly ran in the reference profile' >&2
        exit 1
    fi
    MERGEREG_LTO_MODE=rank MERGEREG_LTO_SEARCH=reference \
        MERGEREG_LTO_END_PHASE=any-region \
        link reference_general_rank -Wl,--load-pass-plugin="$plugin" 2>"$work/reference-general.log"
    grep -Eq '"phase":"whole-functions".*"phase":"branches".*"phase":"any-region"' \
        "$work/reference-general.log"
    MERGEREG_LTO_MODE=rank MERGEREG_LTO_SEARCH=hyfm \
        MERGEREG_LTO_END_PHASE=any-region \
        link hyfm_general_rank -Wl,--load-pass-plugin="$plugin" 2>"$work/hyfm-general.log"
    grep -Eq '"phase":"whole-functions".*"phase":"any-region"' "$work/hyfm-general.log"
    if grep -q '"phase":"branches"' "$work/hyfm-general.log"; then
        echo 'dedicated branch search unexpectedly ran in the HyFM profile' >&2
        exit 1
    fi
fi
{
    id=1
    while [ "$id" -le 70 ]; do
        printf '__attribute__((used, noinline)) unsigned rank_%s(unsigned x) { return x + %s; }\n' \
            "$id" "$id"
        id=$((id + 1))
    done
} >"$work/exhaustive.c"
MERGEREG_LTO_MODE=rank \
    "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 -shared -fPIC \
    -Wl,--load-pass-plugin="$plugin" "$work/exhaustive.c" -o "$work/exhaustive.so" \
    2>"$work/exhaustive.log"
grep -Eq '"whole_fingerprint_comparisons":2415[,}]' "$work/exhaustive.log"
{
    printf 'declare i32 @step(i32, i32)\n'
    printf 'define i32 @long_arms(i1 %%flag, i32 %%value) noinline {\n'
    printf 'entry:\n  br i1 %%flag, label %%left0, label %%right0\n'
    incoming=
    offset=0
    for side in left right; do
        block=0
        input=value
        while [ "$block" -lt 36 ]; do
            result="$side.value$block"
            label="$side$block"
            printf '%s:\n  %%%s = call i32 @step(i32 %%%s, i32 %s)\n' \
                "$label" "$result" "$input" "$((block + offset))"
            input="$result"
            block=$((block + 1))
            if [ "$block" -lt 36 ]; then
                printf '  %%%s.stop = icmp eq i32 %%%s, 0\n' "$label" "$result"
                printf '  br i1 %%%s.stop, label %%join, label %%%s%s\n' \
                    "$label" "$side" "$block"
                incoming="${incoming}${incoming:+, }[ 0, %$label ]"
            else
                printf '  br label %%join\n'
                incoming="${incoming}, [ %$result, %$label ]"
            fi
        done
        offset=100
    done
    printf 'join:\n  %%result = phi i32 %s\n' "$incoming"
    printf '  ret i32 %%result\n}\n'
} >"$work/long-arms.ll"
MERGEREG_LTO_MODE=rank MERGEREG_LTO_START_PHASE=branches \
    MERGEREG_LTO_ATTEMPTS_PER_CANDIDATE=4 \
    "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 -shared -fPIC \
    -Wl,--load-pass-plugin="$plugin" "$work/long-arms.ll" -o "$work/long-arms.so" \
    2>"$work/long-arms.log"
grep -q '"candidates":4,"cost_trials":0,"ir_trials":0,"merges":0,"object_trials":0,"phase":"branches"' \
    "$work/long-arms.log"
MERGEREG_LTO_MODE=apply MERGEREG_LTO_BATCH_SIZE=1 \
    link individual -Wl,--load-pass-plugin="$plugin" 2>"$work/individual.log"
grep -Eq '"cost_trials":2[^}]*"merges":2,"object_trials":0,"phase":"whole-functions"' "$work/individual.log"
text_size() {
    "$size" --format=sysv "$1" | awk '$1 == ".text" {print $2}'
}
before=$(text_size "$work/baseline")
after=$(text_size "$work/apply")
test "$after" -lt "$before"
test "$(text_size "$work/individual")" -eq "$after"
printf 'Linked .text: %s -> %s bytes\n' "$before" "$after"

set --
for n in 0 1 2 3 4 5 6 7; do
    baseline=$("$work/baseline" "$@")
    applied=$("$work/apply" "$@")
    test "$baseline" = "$applied"
    test "$baseline" = "$("$work/individual" "$@")"
    if [ "$reference_enabled" = 1 ]; then
        test "$baseline" = "$("$work/reference" "$@")"
    fi
    set -- "$@" "$n"
done

cat > "$work/reuse-main.c" <<'C'
#include <stdio.h>
unsigned first(unsigned), second(unsigned), third(unsigned);
volatile unsigned state;
int main(int argc, char **argv) {
  (void)argv;
  unsigned a = first((unsigned)argc);
  unsigned b = second((unsigned)argc);
  unsigned c = third((unsigned)argc);
  printf("%u %u %u %u\n", a, b, c, state);
}
C
for name in first second third; do
    {
        printf 'extern volatile unsigned state;\n'
        printf '__attribute__((noinline)) unsigned %s(unsigned x) {\n' "$name"
        for constant in 7 8 9 10 11 12 13 14 15 16 17 18; do
            printf '  x ^= state; state = x + %s;\n' "$constant"
        done
        printf '  return x;\n}\n'
    } >"$work/$name.c"
done
link_reuse() {
    output=$1
    shift
    "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 \
        "$work/reuse-main.c" "$work/first.c" "$work/second.c" "$work/third.c" \
        "$@" -o "$work/$output"
}
link_reuse reuse-baseline
MERGEREG_LTO_MODE=apply MERGEREG_LTO_BATCH_SIZE=1 MERGEREG_LTO_ATTEMPTS_PER_CANDIDATE=1 \
    link_reuse reuse-apply -Wl,--load-pass-plugin="$plugin" 2>"$work/reuse.log"
grep -Eq '"cost_trials":2[^}]*"merges":2,"object_trials":0,"phase":"whole-functions"' "$work/reuse.log"
grep -Eq '"(left|right)":"mergereg\.shared"' "$work/reuse.log"
test "$(text_size "$work/reuse-apply")" -lt "$(text_size "$work/reuse-baseline")"
test "$("$work/reuse-apply" a b)" = "$("$work/reuse-baseline" a b)"

cat > "$work/recursive.c" <<'C'
#include <stdio.h>
static volatile unsigned state;
#define RECURSION(Name)                                                        \
  static __attribute__((noinline)) unsigned Name(unsigned n) {                 \
    if (n <= 1)                                                               \
      return state;                                                           \
    unsigned value = Name(n - 1);                                             \
    state += n;                                                               \
    return value ^ state;                                                     \
  }
RECURSION(recursive_a)
RECURSION(recursive_b)
int main(int argc, char **argv) {
  (void)argv;
  unsigned a = recursive_a((unsigned)argc);
  unsigned b = recursive_b((unsigned)argc + 1);
  printf("%u %u %u\n", a, b, state);
}
C
"$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 \
    "$work/recursive.c" -o "$work/recursive-stock"
MERGEREG_LTO_MODE=apply MERGEREG_LTO_END_PHASE=whole-functions \
    "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 \
    -Wl,--load-pass-plugin="$plugin" "$work/recursive.c" -o "$work/recursive-apply" \
    2>"$work/recursive.log"
grep -Eq '"(left|right)":"recursive_a"' "$work/recursive.log"
grep -Eq '"(left|right)":"recursive_b"' "$work/recursive.log"
test "$(text_size "$work/recursive-apply")" -lt "$(text_size "$work/recursive-stock")"
for count in '' 'a' 'a b c'; do
    test "$("$work/recursive-apply" $count)" = "$("$work/recursive-stock" $count)"
done

cat > "$work/phi-main.c" <<'C'
#include <stdio.h>
unsigned phi_left(unsigned, unsigned);
unsigned phi_right(unsigned, unsigned);
unsigned trace;
int main(int argc, char **argv) {
  (void)argv;
  unsigned a = phi_left((unsigned)argc - 1, 71);
  unsigned b = phi_right((unsigned)argc, 79);
  printf("%u %u %u\n", a, b, trace);
}
C
for name in phi_left phi_right; do
    seed=3
    if [ "$name" = phi_right ]; then seed=5; fi
    cat > "$work/$name.c" <<C
unsigned step(unsigned, unsigned);
__attribute__((noinline))
unsigned $name(unsigned n, unsigned state) {
  unsigned previous = state + $seed;
  for (unsigned i = 0; i < n; ++i) {
    unsigned next = step(state + previous, i);
    next = step(next, 7);
    next = step(next, 17);
    next = step(next, 29);
    next = step(next, 37);
    next = step(next, 43);
    previous = state + $seed;
    state = next;
  }
  return state ^ previous;
}
C
done
link_phi() {
    output=$1
    shift
    "$clang" -O2 -flto=full --ld-path="$lld" -Wl,--lto-O2 \
        "$work/phi-main.c" "$work/phi_left.c" "$work/phi_right.c" "$work/step.o" \
        "$@" -o "$work/$output"
}
link_phi phi-stock
MERGEREG_LTO_ALIGN_COMPLETE_BLOCKS=1 MERGEREG_LTO_END_PHASE=whole-functions \
    link_phi phi-apply -Wl,--load-pass-plugin="$plugin" 2>"$work/phi.log"
grep -q '"align_complete_blocks":true' "$work/phi.log"
grep -Eq '"(left|right)":"phi_left"' "$work/phi.log"
grep -Eq '"(left|right)":"phi_right"' "$work/phi.log"
for args in '' 'a' 'a b c d' 'a b c d e f g h i j'; do
    test "$("$work/phi-apply" $args)" = "$("$work/phi-stock" $args)"
done

case $("$clang" --print-target-triple) in
    aarch64*)
        branch_source="$(dirname "$0")/../examples/c/branch-arms.c"
        "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 \
            "$branch_source" -o "$work/branch-baseline"
        MERGEREG_LTO_MODE=apply \
            "$clang" -Os -flto=full --ld-path="$lld" -Wl,--lto-O2 \
            -Wl,--load-pass-plugin="$plugin" "$branch_source" -o "$work/branch-apply" \
            2>"$work/branch.log"
        grep -Eq '"cost_trials":1[^}]*"merges":1,"object_trials":0,"phase":"branches"' "$work/branch.log"
        test "$(text_size "$work/branch-apply")" -lt "$(text_size "$work/branch-baseline")"
        for arg in '' even; do
            test "$("$work/branch-baseline" $arg)" = "$("$work/branch-apply" $arg)"
        done
        ;;
esac

for name in main encode decode encode2 decode2; do
    "$clang" -Os -flto=thin -c "$work/$name.c" -o "$work/$name.thin.o"
done
MERGEREG_LTO_MODE=rank "$clang" -Os -flto=thin --ld-path="$lld" \
    -Wl,--load-pass-plugin="$plugin" "$work/main.thin.o" "$work/encode.thin.o" \
    "$work/decode.thin.o" "$work/encode2.thin.o" "$work/decode2.thin.o" \
    "$work/step.o" -o "$work/thin" 2>"$work/thin.log"
if grep -q '^mergereg-lto: ' "$work/thin.log"; then
    echo "MergeReg unexpectedly ran on a ThinLTO module" >&2
    exit 1
fi
