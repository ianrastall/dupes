/* dupe: finds files with identical contents. Read-only: it never modifies,
 * moves or deletes anything.
 *
 * - All paths are UTF-8.
 * - dupe_scan() blocks; run it on a worker thread. It has no global state, so
 *   separate scans may run at once. Callbacks run on the calling thread.
 * - Pointers handed to a callback are valid only until that callback returns.
 */
#ifndef DUPE_DUPE_H
#define DUPE_DUPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum dupe_status {
    DUPE_OK = 0,
    DUPE_CANCELLED,
    DUPE_ERR_ARGUMENT,
    DUPE_ERR_ROOT,  /* the root is missing, not a folder, or unreadable */
    DUPE_ERR_MEMORY
} dupe_status;

typedef enum dupe_stage {
    DUPE_STAGE_WALK,   /* listing folders; totals are not known yet and are 0 */
    DUPE_STAGE_SAMPLE, /* hashing the start and end of same-size files */
    DUPE_STAGE_HASH    /* fully hashing the files that still match */
} dupe_stage;

typedef struct dupe_progress {
    dupe_stage stage;
    uint64_t files_done;
    uint64_t files_total;
    uint64_t bytes_done; /* WALK: total size seen. Otherwise: bytes read. */
    uint64_t bytes_total;
} dupe_progress;

typedef struct dupe_file {
    const char *path;
    /* Last write time in 100 ns ticks since 1601-01-01 UTC (a FILETIME). Check
     * this, the size and the ID again before acting on a result. */
    int64_t mtime;
    uint64_t volume;
    uint8_t file_id[16];
    bool has_id; /* false: the file system gave no usable ID */
    /* Files in a group with the same value are hard links to the same data, so
     * deleting one of them frees nothing. They are adjacent in the group. */
    uint32_t physical;
} dupe_file;

typedef struct dupe_group {
    uint64_t size;
    uint8_t digest[32]; /* BLAKE3 of the contents */
    const dupe_file *files;
    size_t file_count;
    uint32_t physical_count; /* always at least 2 */
    uint64_t reclaimable;    /* size * (physical_count - 1) */
} dupe_group;

typedef enum dupe_issue_kind {
    DUPE_ISSUE_LIST,   /* a folder could not be (fully) listed */
    DUPE_ISSUE_OPEN,
    DUPE_ISSUE_READ,
    DUPE_ISSUE_CHANGED, /* the file changed during the scan */
    DUPE_ISSUE_NAME     /* a name in this folder is not valid Unicode */
} dupe_issue_kind;

/* Something was left out of the results; the scan carries on. */
typedef struct dupe_issue {
    dupe_issue_kind kind;
    const char *path;
    uint32_t os_error; /* GetLastError() value, or 0 */
} dupe_issue;

typedef struct dupe_summary {
    uint64_t folders;
    uint64_t files;
    uint64_t bytes;
    uint64_t skipped_links; /* symlinks and junctions, never followed */
    uint64_t skipped_cloud; /* online-only files, never downloaded */
    uint64_t issues;
    uint64_t groups;
    uint64_t reclaimable;
} dupe_summary;

typedef struct dupe_options {
    uint64_t min_size; /* ignore smaller files; 0 acts as 1 (skip empty files) */
} dupe_options;

/* Every callback is optional. */
typedef struct dupe_callbacks {
    void *user;
    /* Called often (per folder, per file and per 1 MiB read): throttle it. */
    void (*on_progress)(void *user, const dupe_progress *progress);
    /* Called once per duplicate group, largest file size first. */
    void (*on_group)(void *user, const dupe_group *group);
    void (*on_issue)(void *user, const dupe_issue *issue);
    /* Polled about as often as on_progress; return true to stop the scan. */
    bool (*should_cancel)(void *user);
} dupe_callbacks;

/* options, callbacks and summary may be NULL. The summary is filled in even
 * when the scan fails or is cancelled. */
dupe_status dupe_scan(const char *root, const dupe_options *options,
                      const dupe_callbacks *callbacks, dupe_summary *summary);

const char *dupe_status_text(dupe_status status);

typedef enum dupe_check_result {
    DUPE_CHECK_SAME,
    DUPE_CHECK_CHANGED,    /* another size, write time or file ID than reported */
    DUPE_CHECK_UNAVAILABLE /* missing, or cannot be opened */
} dupe_check_result;

/* Compares a file with what a scan reported about it, without reading its
 * contents. size is the size of the group it was reported in. */
dupe_check_result dupe_check(const dupe_file *file, uint64_t size);

#ifdef __cplusplus
}
#endif

#endif
