/* no mount table to walk: perf only uses it to find tracefs, which macOS lacks */
#include <stdio.h>
struct mntent { char *mnt_fsname, *mnt_dir, *mnt_type, *mnt_opts; int mnt_freq, mnt_passno; };
static inline FILE *setmntent(const char *f, const char *m) { (void)f; (void)m; return NULL; }
static inline struct mntent *getmntent(FILE *f) { (void)f; return NULL; }
static inline int endmntent(FILE *f) { (void)f; return 1; }
