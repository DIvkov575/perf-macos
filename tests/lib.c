#include <stdint.h>
__attribute__((noinline)) uint32_t chase(const uint32_t *next, long n) {
    uint32_t i = 0; for (long k = 0; k < n; k++) i = next[i]; return i;
}
