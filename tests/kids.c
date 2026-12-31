#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
uint32_t chase(const uint32_t *next, long n);
#define N (1u << 23)
__attribute__((noinline)) void forked_work(uint32_t *n) { volatile uint32_t s = chase(n, 15000000); (void)s; }
__attribute__((noinline)) void parent_work(uint32_t *n) { volatile uint32_t s = chase(n, 15000000); (void)s; }
int main(int c, char **v) {
    char in[64] = ""; if (c > 1 && !strcmp(v[1], "stdin")) { fgets(in, sizeof in, stdin); printf("got: %s env=%s\n", in, getenv("MYVAR")); return 3; }
    uint32_t *n = malloc(N * sizeof *n); for (uint32_t i = 0; i < N; i++) n[i] = i;
    for (uint32_t i = N - 1; i > 0; i--) { uint32_t j = (uint32_t)rand() % i, t = n[i]; n[i] = n[j]; n[j] = t; }
    if (c > 1 && !strcmp(v[1], "forever")) for (;;) parent_work(n);
    if (!fork()) { forked_work(n); _exit(0); } wait(0);
    if (!fork()) { execl("./app", "app", (char *)0); _exit(1); } wait(0);
    parent_work(n); return 0;
}
