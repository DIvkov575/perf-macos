#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
uint32_t chase(const uint32_t *next, long n);
#define N (1u << 23)
static uint32_t *next; volatile uint32_t sink;
__attribute__((noinline)) void lookup_worker(void) { sink = chase(next, 30000000); }
__attribute__((noinline)) void spin_worker(void) { for (volatile long k = 0; k < 300000000; k++); }
static void *t1(void *p) { lookup_worker(); return p; }
static void *t2(void *p) { spin_worker(); return p; }
int main(void) {
    next = malloc(N * sizeof *next);
    for (uint32_t i = 0; i < N; i++) next[i] = i;
    for (uint32_t i = N - 1; i > 0; i--) { uint32_t j = (uint32_t)rand() % i, t = next[i]; next[i] = next[j]; next[j] = t; }
    pthread_t a, b; pthread_create(&a, 0, t1, 0); pthread_create(&b, 0, t2, 0);
    pthread_join(a, 0); pthread_join(b, 0); puts("app done"); return 0;
}
