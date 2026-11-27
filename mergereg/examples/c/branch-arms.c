#include <stdint.h>
#include <stdio.h>

static volatile uint32_t trace;

__attribute__((noinline))
static void step(uint32_t value) {
    trace = (trace << 3) ^ value;
}

__attribute__((noinline))
void finish_odd(uint32_t x) {
    trace ^= x;
}

__attribute__((noinline))
void finish_even(uint32_t x) {
    trace += x;
}

__attribute__((noinline))
void branch_arms(uint32_t x) {
    if (x & 1) {
        step(x + 1);
        step(7);
        step(11);
        step(13);
        step(17);
        step(19);
        finish_odd(x);
    } else {
        step(x + 3);
        step(23);
        step(11);
        step(13);
        step(17);
        step(19);
        finish_even(x);
    }
}

int main(int argc, char **argv) {
    (void)argv;
    branch_arms((uint32_t)argc);
    printf("%u\n", trace);
    return 0;
}
