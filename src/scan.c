/* The duplicate pipeline. Each stage only passes on files that can still match:
 *
 *   walk    list every file; keep sizes that occur more than once
 *   sample  hash the first and last 64 KiB
 *   hash    hash the whole file, then report the groups
 */
#include "blake3.h"
#include "dupe/dupe.h"
#include "platform.h"

#include <stdlib.h>
#include <string.h>

#define SAMPLE_SIZE (64u * 1024)
#define BUFFER_SIZE (1024u * 1024)
#define ARENA_CHUNK (1024u * 1024)

/* Files sampled at once. On a first scan nearly all the time goes into opening
 * them, waiting for the disk and for the virus scanner, so this is not tied to
 * the number of processors. On a hard disk, 16 did 3 to 5 times as many files
 * a second as one. */
#define SAMPLE_THREADS 16

typedef struct arena_chunk {
    struct arena_chunk *next;
    size_t used, cap;
    char data[];
} arena_chunk;

typedef struct found {
    const char *path;
    uint64_t size;
} found;

typedef struct candidate {
    struct candidate *next_done; /* see sampler */
    const char *path;
    plat_info info;
    uint8_t digest[32];
    bool complete; /* digest covers the whole file */
    bool dropped; /* because of this issue: */
    dupe_issue_kind issue;
    uint32_t os_error;
} candidate;

typedef struct cluster { /* hard links to one physical file */
    const candidate *first;
    size_t count;
} cluster;

typedef struct scan {
    dupe_callbacks cb;
    dupe_summary sum;
    dupe_progress progress;
    dupe_status status;
    uint64_t min_size;
    arena_chunk *paths;
    uint8_t *buffer;

    found *found;
    size_t found_count, found_cap;
    const char **dirs; /* stack of folders still to list */
    size_t dir_count, dir_cap;
    candidate *cand;
    size_t cand_count;
} scan;

/* ---- helpers ---- */

static bool fail(scan *s, dupe_status status)
{
    s->status = status;
    return false;
}

static void issue(scan *s, dupe_issue_kind kind, const char *path, uint32_t err)
{
    dupe_issue i = {kind, path, err};
    s->sum.issues++;
    if (s->cb.on_issue) s->cb.on_issue(s->cb.user, &i);
}

/* Reports progress; false if the scan should stop. */
static bool tick(scan *s)
{
    if (s->cb.on_progress) s->cb.on_progress(s->cb.user, &s->progress);
    if (s->cb.should_cancel && s->cb.should_cancel(s->cb.user)) return fail(s, DUPE_CANCELLED);
    return true;
}

static void begin_stage(scan *s, dupe_stage stage)
{
    memset(&s->progress, 0, sizeof s->progress);
    s->progress.stage = stage;
}

/* Makes room for one more element; false if out of memory. */
static bool reserve(void **items, size_t count, size_t *cap, size_t item_size)
{
    if (count < *cap) return true;
    size_t next = *cap ? *cap * 2 : 1024;
    if (next > SIZE_MAX / item_size) return false;
    void *p = realloc(*items, next * item_size);
    if (!p) return false;
    *items = p;
    *cap = next;
    return true;
}

static const char *join_path(scan *s, const char *dir, const char *name)
{
    size_t d = strlen(dir), n = strlen(name);
    bool slash = d && (dir[d - 1] == '\\' || dir[d - 1] == '/');
    size_t need = d + !slash + n + 1;

    arena_chunk *c = s->paths;
    if (!c || c->cap - c->used < need) {
        size_t cap = need > ARENA_CHUNK ? need : ARENA_CHUNK;
        c = malloc(sizeof *c + cap);
        if (!c) return NULL;
        c->next = s->paths;
        c->used = 0;
        c->cap = cap;
        s->paths = c;
    }
    char *out = c->data + c->used;
    c->used += need;
    memcpy(out, dir, d);
    if (!slash) out[d++] = '\\';
    memcpy(out + d, name, n + 1);
    return out;
}

/* ---- ordering ---- */

static int by_size_then_path(const void *pa, const void *pb)
{
    const found *a = pa, *b = pb;
    if (a->size != b->size) return a->size > b->size ? -1 : 1;
    return strcmp(a->path, b->path);
}

static int by_path(const void *pa, const void *pb)
{
    return strcmp(((const candidate *)pa)->path, ((const candidate *)pb)->path);
}

static int by_content_then_identity(const void *pa, const void *pb)
{
    const candidate *a = pa, *b = pb;
    if (a->info.size != b->info.size) return a->info.size > b->info.size ? -1 : 1;
    int c = memcmp(a->digest, b->digest, sizeof a->digest);
    if (c) return c;
    if (a->info.volume != b->info.volume) return a->info.volume < b->info.volume ? -1 : 1;
    c = memcmp(a->info.id, b->info.id, sizeof a->info.id);
    return c ? c : strcmp(a->path, b->path);
}

static int by_first_path(const void *pa, const void *pb)
{
    return strcmp(((const cluster *)pa)->first->path, ((const cluster *)pb)->first->path);
}

static bool same_content(const candidate *a, const candidate *b)
{
    return a->info.size == b->info.size && memcmp(a->digest, b->digest, sizeof a->digest) == 0;
}

static bool same_physical(const candidate *a, const candidate *b)
{
    return a->info.has_id && b->info.has_id && a->info.volume == b->info.volume &&
           memcmp(a->info.id, b->info.id, sizeof a->info.id) == 0;
}

/* For a run sorted by by_content_then_identity. */
static uint32_t count_physical(const candidate *c, size_t n)
{
    uint32_t count = n ? 1 : 0;
    for (size_t i = 1; i < n; i++) count += !same_physical(&c[i - 1], &c[i]);
    return count;
}

static size_t run_length(const candidate *c, size_t n)
{
    size_t len = 1;
    while (len < n && same_content(&c[0], &c[len])) len++;
    return len;
}

/* Removes dropped candidates and returns the new count. */
static size_t compact(candidate *c, size_t n)
{
    size_t kept = 0;
    for (size_t i = 0; i < n; i++)
        if (!c[i].dropped) c[kept++] = c[i];
    return kept;
}

/* ---- stage 1: walk ---- */

static bool add_entry(scan *s, const char *dir, const plat_entry *e)
{
    switch (e->kind) {
    case PLAT_LINK: s->sum.skipped_links++; return true;
    case PLAT_CLOUD: s->sum.skipped_cloud++; return true;
    case PLAT_IGNORED: return true;
    case PLAT_BAD_NAME: issue(s, DUPE_ISSUE_NAME, dir, 0); return true;
    case PLAT_FILE:
        s->sum.files++;
        s->sum.bytes += e->size;
        s->progress.files_done = s->sum.files;
        s->progress.bytes_done = s->sum.bytes;
        if (e->size < s->min_size) return true;
        break;
    case PLAT_DIR: break;
    }

    const char *path = join_path(s, dir, e->name);
    if (!path) return fail(s, DUPE_ERR_MEMORY);

    if (e->kind == PLAT_DIR) {
        if (!reserve((void **)&s->dirs, s->dir_count, &s->dir_cap, sizeof *s->dirs))
            return fail(s, DUPE_ERR_MEMORY);
        s->dirs[s->dir_count++] = path;
    } else {
        if (!reserve((void **)&s->found, s->found_count, &s->found_cap, sizeof *s->found))
            return fail(s, DUPE_ERR_MEMORY);
        s->found[s->found_count++] = (found){path, e->size};
    }
    return true;
}

static bool list_folder(scan *s, const char *path, bool is_root)
{
    uint32_t err;
    plat_entry e;
    plat_dir *dir = plat_dir_open(path, &err);
    if (!dir) {
        issue(s, DUPE_ISSUE_LIST, path, err);
        return is_root ? fail(s, DUPE_ERR_ROOT) : true;
    }
    s->sum.folders++;

    bool ok = true;
    while (ok && plat_dir_next(dir, &e, &err)) ok = add_entry(s, path, &e);
    plat_dir_close(dir);
    if (ok && err) issue(s, DUPE_ISSUE_LIST, path, err);
    return ok && tick(s);
}

static bool walk(scan *s, const char *root)
{
    begin_stage(s, DUPE_STAGE_WALK);
    if (!tick(s) || !list_folder(s, root, true)) return false;
    while (s->dir_count)
        if (!list_folder(s, s->dirs[--s->dir_count], false)) return false;
    return true;
}

/* Turns every file whose size is not unique into a candidate. */
static bool pick_candidates(scan *s)
{
    size_t n = s->found_count, total = 0;
    if (n) qsort(s->found, n, sizeof *s->found, by_size_then_path);

    for (int pass = 0; pass < 2; pass++) {
        for (size_t i = 0, end; i < n; i = end) {
            for (end = i + 1; end < n && s->found[end].size == s->found[i].size;) end++;
            if (end - i < 2) continue;
            if (pass == 0) {
                total += end - i;
                continue;
            }
            for (size_t k = i; k < end; k++) {
                candidate *c = &s->cand[s->cand_count++];
                c->path = s->found[k].path;
                c->info.size = s->found[k].size;
            }
        }
        if (total == 0) break;
        if (pass == 0 && !(s->cand = calloc(total, sizeof *s->cand)))
            return fail(s, DUPE_ERR_MEMORY);
    }
    free(s->found);
    s->found = NULL;
    return true;
}

/* ---- stages 2 and 3: hashing ---- */

static uint64_t sample_bytes(uint64_t size)
{
    return size < 2 * SAMPLE_SIZE ? size : 2 * SAMPLE_SIZE;
}

static void drop(candidate *c, dupe_issue_kind kind, uint32_t err)
{
    c->dropped = true;
    c->issue = kind;
    c->os_error = err;
}

typedef struct reader {
    uint8_t *buffer;
    uint32_t size;
    scan *scan; /* to report progress to while reading, or NULL */
} reader;

/* False if the file was dropped or the scan should stop. */
static bool hash_range(const reader *r, candidate *c, plat_file *f, blake3_hasher *h,
                       uint64_t at, uint64_t end)
{
    while (at < end) {
        uint64_t left = end - at;
        uint32_t got, err, want = left < r->size ? (uint32_t)left : r->size;
        if (!plat_file_read(f, at, r->buffer, want, &got, &err)) {
            drop(c, DUPE_ISSUE_READ, err);
            return false;
        }
        if (got == 0) { /* shorter than it was a moment ago */
            drop(c, DUPE_ISSUE_CHANGED, 0);
            return false;
        }
        blake3_hasher_update(h, r->buffer, got);
        at += got;
        if (r->scan) {
            r->scan->progress.bytes_done += got;
            if (!tick(r->scan)) return false;
        }
    }
    return true;
}

/* Fills in c->digest. Drops the file if it cannot be read or does not hold
 * still. Touches nothing but c and what r points to. */
static void hash_contents(const reader *r, candidate *c, bool sample)
{
    uint32_t err;
    plat_info before, after;
    const uint64_t size = c->info.size, planned = sample ? sample_bytes(size) : size;

    plat_file *f = plat_file_open(c->path, &err);
    if (!f || !plat_file_info(f, &before, &err)) {
        drop(c, DUPE_ISSUE_OPEN, err);
    } else if (before.size != size || (!sample && before.mtime != c->info.mtime)) {
        drop(c, DUPE_ISSUE_CHANGED, 0);
    } else {
        blake3_hasher h;
        blake3_hasher_init(&h);
        bool ok;
        if (planned == size) {
            ok = hash_range(r, c, f, &h, 0, size);
        } else {
            ok = hash_range(r, c, f, &h, 0, SAMPLE_SIZE) &&
                 hash_range(r, c, f, &h, size - SAMPLE_SIZE, size);
        }
        if (ok) {
            blake3_hasher_finalize(&h, c->digest, sizeof c->digest);
            c->complete = planned == size;
            c->info = before;
            if (!plat_file_info(f, &after, &err) || after.size != before.size ||
                after.mtime != before.mtime)
                drop(c, DUPE_ISSUE_CHANGED, err);
        }
    }
    plat_file_close(f);
}

/* Reports a file that hash_contents() is done with; false to stop the scan.
 * Dropped files count as done, so that progress still reaches 100%. */
static bool settle(scan *s, const candidate *c, uint64_t bytes_done)
{
    if (c->dropped) issue(s, c->issue, c->path, c->os_error);
    s->progress.bytes_done = bytes_done;
    s->progress.files_done++;
    return tick(s);
}

static bool hash_whole_file(scan *s, candidate *c)
{
    const reader r = {s->buffer, BUFFER_SIZE, s};
    const uint64_t bytes_done = s->progress.bytes_done + c->info.size;
    hash_contents(&r, c, false);
    return s->status == DUPE_OK && settle(s, c, bytes_done);
}

/* Threads take candidates in order and hand them back through a list, so that
 * only the calling thread touches the scan and runs callbacks. */
typedef struct sampler {
    plat_monitor *monitor; /* guards the rest */
    candidate *next, *end; /* still to do */
    candidate *done;       /* linked by next_done */
} sampler;

typedef struct sample_worker {
    sampler *sampler;
    uint8_t *buffer; /* 2 * SAMPLE_SIZE */
    plat_thread *thread;
} sample_worker;

static void run_sample_worker(void *arg)
{
    const sample_worker *w = arg;
    const reader r = {w->buffer, 2 * SAMPLE_SIZE, NULL};
    sampler *q = w->sampler;

    plat_monitor_enter(q->monitor);
    while (q->next != q->end) {
        candidate *c = q->next++;
        plat_monitor_leave(q->monitor);
        hash_contents(&r, c, true);
        plat_monitor_enter(q->monitor);
        c->next_done = q->done;
        q->done = c;
        plat_monitor_wake(q->monitor);
    }
    plat_monitor_leave(q->monitor);
}

/* Reports files as they are finished; false to stop the scan. */
static bool settle_samples(scan *s, sampler *q)
{
    for (size_t left = s->cand_count; left;) {
        plat_monitor_enter(q->monitor);
        if (!q->done) plat_monitor_wait(q->monitor, 50);
        candidate *c = q->done;
        q->done = NULL;
        plat_monitor_leave(q->monitor);

        if (!c && !tick(s)) return false; /* stay responsive while files are slow */
        for (; c; c = c->next_done, left--)
            if (!settle(s, c, s->progress.bytes_done + sample_bytes(c->info.size))) return false;
    }
    return true;
}

static bool sample_all(scan *s)
{
    if (!s->cand_count) return true;
    sample_worker workers[SAMPLE_THREADS] = {0};
    sampler q = {plat_monitor_new(), s->cand, s->cand + s->cand_count, NULL};
    uint8_t *buffers = malloc((size_t)SAMPLE_THREADS * 2 * SAMPLE_SIZE);
    size_t started = 0;

    if (q.monitor && buffers) {
        while (started < SAMPLE_THREADS && started < s->cand_count) {
            sample_worker *w = &workers[started];
            w->sampler = &q;
            w->buffer = buffers + started * 2 * SAMPLE_SIZE;
            w->thread = plat_thread_start(run_sample_worker, w);
            if (!w->thread) break; /* fewer will do */
            started++;
        }
    }
    const bool ok = started ? settle_samples(s, &q) : fail(s, DUPE_ERR_MEMORY);

    if (started) {
        plat_monitor_enter(q.monitor);
        q.next = q.end; /* if stopped early: finish only the files in hand */
        plat_monitor_leave(q.monitor);
    }
    while (started) plat_thread_join(workers[--started].thread);
    free(buffers);
    free(q.monitor);
    return ok;
}

static bool sample_candidates(scan *s)
{
    begin_stage(s, DUPE_STAGE_SAMPLE);
    s->progress.files_total = s->cand_count;
    for (size_t i = 0; i < s->cand_count; i++)
        s->progress.bytes_total += sample_bytes(s->cand[i].info.size);

    /* Folder by folder, which mostly is how files lie on the disk. */
    if (s->cand_count) qsort(s->cand, s->cand_count, sizeof *s->cand, by_path);
    if (!sample_all(s)) return false;

    /* Keep only runs that still hold two or more separate files. */
    size_t n = compact(s->cand, s->cand_count), kept = 0;
    if (n) qsort(s->cand, n, sizeof *s->cand, by_content_then_identity);
    for (size_t i = 0, len; i < n; i += len) {
        len = run_length(&s->cand[i], n - i);
        if (count_physical(&s->cand[i], len) < 2) continue;
        memmove(&s->cand[kept], &s->cand[i], len * sizeof *s->cand);
        kept += len;
    }
    s->cand_count = kept;
    return true;
}

static bool report_group(scan *s, const candidate *c, size_t n)
{
    const uint32_t physical = count_physical(c, n);
    if (physical < 2) return true;

    dupe_file *files = malloc(n * sizeof *files);
    cluster *clusters = calloc(physical, sizeof *clusters);
    if (!files || !clusters) {
        free(files);
        free(clusters);
        return fail(s, DUPE_ERR_MEMORY);
    }

    size_t k = 0;
    for (size_t i = 0; i < n; i++) {
        if (i && !same_physical(&c[i - 1], &c[i])) k++;
        if (!clusters[k].count++) clusters[k].first = &c[i];
    }
    qsort(clusters, physical, sizeof *clusters, by_first_path);

    size_t out = 0;
    for (uint32_t p = 0; p < physical; p++) {
        for (size_t i = 0; i < clusters[p].count; i++) {
            const candidate *m = &clusters[p].first[i];
            dupe_file *f = &files[out++];
            f->path = m->path;
            f->mtime = m->info.mtime;
            f->volume = m->info.volume;
            memcpy(f->file_id, m->info.id, sizeof f->file_id);
            f->has_id = m->info.has_id;
            f->physical = p;
        }
    }

    dupe_group g = {0};
    g.size = c->info.size;
    memcpy(g.digest, c->digest, sizeof g.digest);
    g.files = files;
    g.file_count = n;
    g.physical_count = physical;
    g.reclaimable = g.size * (physical - 1);
    s->sum.groups++;
    s->sum.reclaimable += g.reclaimable;
    if (s->cb.on_group) s->cb.on_group(s->cb.user, &g);

    free(files);
    free(clusters);
    return true;
}

/* Hard links are adjacent within a run, so each physical file is read once. */
static bool needs_hash(const candidate *run, size_t i)
{
    return !run[i].complete && (i == 0 || !same_physical(&run[i - 1], &run[i]));
}

static bool hash_run(scan *s, candidate *run, size_t n)
{
    if (!run[0].complete) {
        size_t source = 0;
        for (size_t i = 0; i < n; i++) {
            if (i == 0 || !same_physical(&run[i - 1], &run[i])) {
                source = i;
                if (!hash_whole_file(s, &run[i])) return false;
            } else {
                memcpy(run[i].digest, run[source].digest, sizeof run[i].digest);
                run[i].complete = run[source].complete;
                run[i].dropped = run[source].dropped;
            }
        }
        n = compact(run, n);
        if (n) qsort(run, n, sizeof *run, by_content_then_identity);
    }
    for (size_t i = 0, len; i < n; i += len) {
        len = run_length(&run[i], n - i);
        if (!report_group(s, &run[i], len)) return false;
    }
    return true;
}

static bool hash_candidates(scan *s)
{
    const size_t n = s->cand_count;
    begin_stage(s, DUPE_STAGE_HASH);
    for (size_t i = 0, len; i < n; i += len) {
        len = run_length(&s->cand[i], n - i);
        for (size_t k = 0; k < len; k++) {
            if (!needs_hash(&s->cand[i], k)) continue;
            s->progress.files_total++;
            s->progress.bytes_total += s->cand[i].info.size;
        }
    }
    if (!tick(s)) return false;

    for (size_t i = 0, len; i < n; i += len) {
        /* Measure first: hashing rewrites the digests that delimit the run. */
        len = run_length(&s->cand[i], n - i);
        if (!hash_run(s, &s->cand[i], len)) return false;
    }
    return true;
}

/* ---- API ---- */

dupe_status dupe_scan(const char *root, const dupe_options *options,
                      const dupe_callbacks *callbacks, dupe_summary *summary)
{
    scan s = {0};
    if (summary) memset(summary, 0, sizeof *summary);
    if (!root || !*root) return DUPE_ERR_ARGUMENT;

    if (callbacks) s.cb = *callbacks;
    s.min_size = options && options->min_size ? options->min_size : 1;

    uint32_t err;
    char *full = plat_absolute(root, &err);
    if (!full) return DUPE_ERR_ROOT;

    s.buffer = malloc(BUFFER_SIZE);
    if (!s.buffer) fail(&s, DUPE_ERR_MEMORY);
    else if (walk(&s, full) && pick_candidates(&s) && sample_candidates(&s)) hash_candidates(&s);

    if (summary) *summary = s.sum;
    free(s.cand);
    free(s.found);
    free(s.dirs);
    free(s.buffer);
    free(full);
    while (s.paths) {
        arena_chunk *next = s.paths->next;
        free(s.paths);
        s.paths = next;
    }
    return s.status;
}

dupe_check_result dupe_check(const dupe_file *file, uint64_t size)
{
    uint32_t err;
    plat_info now;
    plat_file *f = plat_file_open(file->path, &err);
    if (!f) return DUPE_CHECK_UNAVAILABLE;
    const bool ok = plat_file_info(f, &now, &err);
    plat_file_close(f);
    if (!ok) return DUPE_CHECK_UNAVAILABLE;

    if (now.size != size || now.mtime != file->mtime || now.has_id != file->has_id)
        return DUPE_CHECK_CHANGED;
    if (file->has_id && (now.volume != file->volume ||
                         memcmp(now.id, file->file_id, sizeof now.id) != 0))
        return DUPE_CHECK_CHANGED;
    return DUPE_CHECK_SAME;
}

const char *dupe_status_text(dupe_status status)
{
    switch (status) {
    case DUPE_OK: return "finished";
    case DUPE_CANCELLED: return "cancelled";
    case DUPE_ERR_ARGUMENT: return "invalid argument";
    case DUPE_ERR_ROOT: return "cannot read that folder";
    case DUPE_ERR_MEMORY: return "out of memory";
    }
    return "unknown status";
}
