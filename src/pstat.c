/* rootless "perf stat" for macOS: per-process kernel counters, no private frameworks */
#include <libproc.h>
#include <stdio.h>
#include <sys/wait.h>
#include <sys/resource.h>
#include <time.h>
#include <unistd.h>
#include <signal.h>
int main(int c,char**v){
  if(c<2){fprintf(stderr,"usage: pstat cmd [args]\n");return 2;}
  struct timespec a,b; clock_gettime(CLOCK_MONOTONIC,&a);
  pid_t p=fork(); if(p<0){perror("fork");return 1;}
  if(!p){execvp(v[1],v+1);perror(v[1]);_exit(127);}
  signal(SIGINT,SIG_IGN);
  siginfo_t si; waitid(P_PID,p,&si,WEXITED|WNOWAIT);   /* leave zombie so counters survive */
  clock_gettime(CLOCK_MONOTONIC,&b);
  struct rusage_info_v6 r; int e=proc_pid_rusage(p,RUSAGE_INFO_V6,(rusage_info_t*)&r);
  int st; waitpid(p,&st,0);
  if(e){perror("proc_pid_rusage");return 1;}
  double s=(b.tv_sec-a.tv_sec)+(b.tv_nsec-a.tv_nsec)/1e9;
  uint64_t cy=r.ri_cycles,in=r.ri_instructions,pc=r.ri_pcycles,pi=r.ri_pinstructions;
  fprintf(stderr,"\n%16llu cycles\n%16llu instructions   # %.2f IPC\n",cy,in,cy?(double)in/cy:0);
  fprintf(stderr,"%16llu P-core cycles  # %.1f%% of cycles\n%16llu P-core instr\n",pc,cy?100.0*pc/cy:0,pi);
  fprintf(stderr,"%16.1f MB peak footprint\n%16.6f s elapsed\n",r.ri_lifetime_max_phys_footprint/1048576.0,s);
  return WIFEXITED(st)?WEXITSTATUS(st):128+WTERMSIG(st);
}
