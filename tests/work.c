#include <libproc.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/resource.h>
#include <sys/wait.h>
#include <unistd.h>
static void *spin(void *p){ for(volatile long i=0;i<(long)p;i++) {} return 0; }
static void report(const char *who){ struct rusage_info_v4 r; proc_pid_rusage(getpid(),RUSAGE_INFO_V4,(rusage_info_t*)&r); FILE*f=fopen("truth","a"); fprintf(f,"%s %d %llu %llu\n",who,getpid(),r.ri_instructions,r.ri_cycles); fclose(f); }
int main(){
    if(!fork()){ pthread_t t; pthread_create(&t,0,spin,(void*)300000000L); spin((void*)100000000L); pthread_join(t,0); report("child"); _exit(0); }
    spin((void*)200000000L); wait(0); report("parent"); return 0; }
