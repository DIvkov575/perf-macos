#undef _FORTIFY_SOURCE
#define _FORTIFY_SOURCE 0
/* definitions the raw kernel uapi headers expect */
#ifndef __ASSEMBLER__
#undef __weak                 /* clang predefines it for Objective-C */
#define __weak __attribute__((weak))
#include <strings.h>   /* before the kernel headers turn fls() into a macro */
#include <sys/param.h>
#include <sys/mount.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <unistd.h>
#include <sys/types.h>
#include <sched.h>
typedef long long loff_t;
typedef off_t off64_t;
#define O_PATH 0
#include <sys/syscall.h>
/* Linux system call numbers mean nothing to XNU (it kills the process with SIGSYS) */
static inline long linux_syscall_(long n, ...) { (void)n; errno = ENOSYS; return -1; }
#define syscall(...) linux_syscall_(__VA_ARGS__)
#define SYS_capget (-1)
#include <sys/stat.h>
#define stat64 stat
#define lstat64 lstat
#define fstat64 fstat
#include <stdlib.h>
static inline void *reallocarray(void *p, size_t n, size_t s) { size_t t; if (__builtin_mul_overflow(n, s, &t)) { errno = ENOMEM; return 0; } return realloc(p, t); }
union sigval;
static inline int sigqueue(int p, int s, const union sigval v) { (void)v; return kill(p, s); }
#define CLONE_FS 0x200
#define CLONE_NEWNS 0x20000
#define CLONE_NEWPID 0x20000000
static inline int setns(int fd, int t) { (void)fd; (void)t; errno = ENOSYS; return -1; }
static inline int unshare(int f) { (void)f; return 0; }
#define O_LARGEFILE 0
#define open64 open
#define lseek64 lseek
#define __GNUC_PREREQ(a, b) ((__GNUC__ > (a)) || (__GNUC__ == (a) && __GNUC_MINOR__ >= (b)))
static inline int linux_mount_(const void *a, ...) { (void)a; errno = ENOSYS; return -1; }
#define mount(a, ...) linux_mount_(a, __VA_ARGS__)
#define __NR_perf_event_open 241
#ifndef __force
#define __force
#endif
#ifndef __user
#define __user
#endif
#ifndef __bitwise
#define __bitwise
#endif
#ifndef __attribute_const__
#define __attribute_const__ __attribute__((const))
#endif
#endif
