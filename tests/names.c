/* `hidden` is stripped from the symbol table; the exported function before it must not claim it. */
__attribute__((noinline)) void visible_neighbour(void) { __asm__ volatile(""); }
__attribute__((noinline)) static void hidden(void) { for (volatile long i = 0; i < 1000000000L; i++) {} }
int main(void) { visible_neighbour(); hidden(); return 0; }
