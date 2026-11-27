#include <stdint.h>
#include <stdio.h>

static volatile uint32_t trace;

__attribute__((noinline))
static uint32_t step(uint32_t x, uint32_t factor) {
    trace = (trace << 3) ^ factor;
    return x * factor;
}

__attribute__((noinline))
uint32_t encode(uint32_t x) {
    x = step(x, 3);
    x = step(x, 7);
    x = step(x, 11);
    x = step(x, 13);
    x = step(x, 17);
    return step(x, 19);
}

__attribute__((noinline))
uint32_t decode(uint32_t x) {
    x = step(x, 5);
    x = step(x, 7);
    x = step(x, 11);
    x = step(x, 13);
    x = step(x, 17);
    return step(x, 19);
}

int main(int argc, char **argv) {
    (void)argv;
    uint32_t encoded = encode((uint32_t)argc);
    uint32_t decoded = decode((uint32_t)argc);
    printf("%u %u %u\n", encoded, decoded, trace);
    return 0;
}
