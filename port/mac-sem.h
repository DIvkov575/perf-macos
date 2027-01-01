/* macOS has no unnamed POSIX semaphores; `perf sched replay` needs them. */
#include <pthread.h>
#include <semaphore.h>
typedef struct { pthread_mutex_t m; pthread_cond_t c; unsigned n; } mac_sem_t;
static inline int mac_sem_init(mac_sem_t *s, int shared, unsigned n) {
    (void)shared; s->n = n;
    return pthread_mutex_init(&s->m, NULL) || pthread_cond_init(&s->c, NULL) ? -1 : 0;
}
static inline int mac_sem_wait(mac_sem_t *s) {
    pthread_mutex_lock(&s->m);
    while (!s->n) pthread_cond_wait(&s->c, &s->m);
    s->n--;
    return pthread_mutex_unlock(&s->m) ? -1 : 0;
}
static inline int mac_sem_post(mac_sem_t *s) {
    pthread_mutex_lock(&s->m);
    s->n++;
    pthread_cond_signal(&s->c);
    return pthread_mutex_unlock(&s->m) ? -1 : 0;
}
static inline int mac_sem_destroy(mac_sem_t *s) {
    return pthread_cond_destroy(&s->c) || pthread_mutex_destroy(&s->m) ? -1 : 0;
}
#define sem_t mac_sem_t
#define sem_init mac_sem_init
#define sem_wait mac_sem_wait
#define sem_post mac_sem_post
#define sem_destroy mac_sem_destroy
