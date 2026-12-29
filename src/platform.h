/* The only operating system access the scanner has. Paths are UTF-8. */
#ifndef DUPE_PLATFORM_H
#define DUPE_PLATFORM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct plat_dir plat_dir;
typedef struct plat_file plat_file;
typedef struct plat_thread plat_thread;
typedef struct plat_monitor plat_monitor;

typedef enum plat_kind {
    PLAT_FILE,
    PLAT_DIR,
    PLAT_LINK,    /* symlink or junction */
    PLAT_CLOUD,   /* contents are not stored locally */
    PLAT_IGNORED, /* recycle bin and volume metadata */
    PLAT_BAD_NAME /* name cannot be represented as UTF-8 */
} plat_kind;

typedef struct plat_entry {
    plat_kind kind;
    const char *name; /* valid until the next plat_dir_* call */
    uint64_t size;
} plat_entry;

typedef struct plat_info {
    uint64_t size;
    int64_t mtime;
    uint64_t volume;
    uint8_t id[16];
    bool has_id;
} plat_info;

/* Every function that can fail stores the OS error in *err, 0 meaning none. */

/* Absolute form of path, to be released with free(). NULL on failure. */
char *plat_absolute(const char *path, uint32_t *err);

plat_dir *plat_dir_open(const char *path, uint32_t *err);
/* False at the end (*err == 0) or on failure (*err != 0). */
bool plat_dir_next(plat_dir *dir, plat_entry *entry, uint32_t *err);
void plat_dir_close(plat_dir *dir);

plat_file *plat_file_open(const char *path, uint32_t *err);
bool plat_file_info(plat_file *file, plat_info *info, uint32_t *err);
/* Reads up to len bytes; *got == 0 means end of file. */
bool plat_file_read(plat_file *file, uint64_t offset, void *buf, uint32_t len, uint32_t *got,
                    uint32_t *err);
void plat_file_close(plat_file *file);

/* NULL on failure. Joining also releases the thread. */
plat_thread *plat_thread_start(void (*run)(void *arg), void *arg);
void plat_thread_join(plat_thread *thread);

/* A lock with a condition to wait for. */
plat_monitor *plat_monitor_new(void); /* NULL if out of memory; release with free() */
void plat_monitor_enter(plat_monitor *m);
void plat_monitor_leave(plat_monitor *m);
/* Call these two inside. Waiting may also end early, for no reason. */
void plat_monitor_wait(plat_monitor *m, uint32_t milliseconds);
void plat_monitor_wake(plat_monitor *m);

#endif
