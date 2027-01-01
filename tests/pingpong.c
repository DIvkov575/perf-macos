#include <pthread.h>
#include <unistd.h>
int a[2], b[2];
void *pong(void *x){ char c; for(int i=0;i<2000;i++){ read(a[0],&c,1); write(b[1],&c,1);} return 0; }
int main(){ pipe(a); pipe(b); pthread_t t; pthread_create(&t,0,pong,0); char c=0; for(int i=0;i<2000;i++){ write(a[1],&c,1); read(b[0],&c,1);} pthread_join(t,0); usleep(100000); return 0; }   /* alive while the trace is read */
