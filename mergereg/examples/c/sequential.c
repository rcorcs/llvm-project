#include <stdint.h>
#include <stdio.h>

static volatile uint32_t trace;

__attribute__((noinline))
static void step(uint32_t value) {
    trace = (trace << 3) ^ value;
}

__attribute__((noinline))
void sequential(uint32_t x) {
    if (x & 1) {
        step(x + 3);
        step(7);
        step(11);
        step(13);
        step(17);
        step(19);
    }

    if (x & 2) {
        step(x + 5);
        step(23);
        step(29);
        step(31);
        step(37);
        step(41);
    }
}

int main(int argc, char **argv) {
    (void)argv;
    sequential((uint32_t)argc);
    printf("%u\n", trace);
    return 0;
}
