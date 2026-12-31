/* Loaded into the profiled program: logs every Mach-O image and where it sits. */
#include <dlfcn.h>
#include <fcntl.h>
#include <mach-o/dyld.h>
#include <mach-o/dyld_images.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

static void note_dyld(void);
static void note(const struct mach_header *mh, intptr_t slide) {
    const char *dir = getenv("MACPERF_DIR");
    Dl_info d;
    if (!dir || !dladdr(mh, &d) || !d.dli_fname) return;
    char path[1024], line[1200];
    snprintf(path, sizeof path, "%s/maps.%d", dir, getpid());
    int n = snprintf(line, sizeof line, "%llx\t%llx\t%s\n", (unsigned long long)(uintptr_t)mh,
                     (unsigned long long)slide, d.dli_fname);
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd >= 0) { write(fd, line, n); close(fd); }
}
static void after_fork(void) {
    note_dyld();
    for (uint32_t i = 0; i < _dyld_image_count(); i++) note(_dyld_get_image_header(i), _dyld_get_image_vmaddr_slide(i));
}
static void note_dyld(void) {          /* dyld is not in its own image list */
    struct task_dyld_info ti; mach_msg_type_number_t n = TASK_DYLD_INFO_COUNT;
    if (task_info(mach_task_self(), TASK_DYLD_INFO, (task_info_t)&ti, &n)) return;
    const struct dyld_all_image_infos *all = (const void *)ti.all_image_info_addr;
    const char *dir = getenv("MACPERF_DIR");
    char path[1024], line[128];
    if (!dir) return;
    snprintf(path, sizeof path, "%s/maps.%d", dir, getpid());
    int len = snprintf(line, sizeof line, "%llx\t0\t/usr/lib/dyld\n", (unsigned long long)(uintptr_t)all->dyldImageLoadAddress);
    int fd = open(path, O_WRONLY | O_APPEND | O_CREAT, 0644);
    if (fd >= 0) { write(fd, line, len); close(fd); }
}
__attribute__((constructor)) static void start(void) {
    note_dyld();
    _dyld_register_func_for_add_image(note);
    pthread_atfork(NULL, NULL, after_fork);
}
