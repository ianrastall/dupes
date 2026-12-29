/* Runs real scans over small trees built in a temporary folder. */
#include "check.h"
#include "dupe/dupe.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define BIG (400u * 1024) /* larger than both samples together */

static wchar_t g_base[MAX_PATH]; /* \\?\C:\...\dupe-test-<pid> */
static wchar_t g_root[MAX_PATH]; /* the current test's folder */

/* ---- building trees ---- */

static const wchar_t *at(const wchar_t *name)
{
    static wchar_t slots[4][1024];
    static int next;
    wchar_t *p = slots[next++ % 4];
    swprintf(p, 1024, L"%ls\\%ls", g_root, name);
    return p;
}

static void begin(const wchar_t *name)
{
    swprintf(g_root, MAX_PATH, L"%ls\\%ls", g_base, name);
    CHECK(CreateDirectoryW(g_root, NULL));
}

static void folder(const wchar_t *name) { CHECK(CreateDirectoryW(at(name), NULL)); }

/* size bytes of `fill`, with one different byte at `odd` if that is in range. */
static void file(const wchar_t *name, size_t size, char fill, size_t odd)
{
    char *data = malloc(size + 1);
    DWORD n = 0;
    HANDLE h = CreateFileW(at(name), GENERIC_WRITE, 0, NULL, CREATE_NEW, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE && data);
    if (h != INVALID_HANDLE_VALUE && data) {
        memset(data, fill, size);
        if (odd < size) data[odd] = '#';
        CHECK(WriteFile(h, data, (DWORD)size, &n, NULL) && n == size);
        CloseHandle(h);
    }
    free(data);
}

#define SAME SIZE_MAX /* no odd byte */

static void remove_tree(const wchar_t *path)
{
    wchar_t *child = malloc(2048 * sizeof *child);
    WIN32_FIND_DATAW d;
    if (!child) return;
    swprintf(child, 2048, L"%ls\\*", path);
    HANDLE h = FindFirstFileW(child, &d);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(d.cFileName, L".") || !wcscmp(d.cFileName, L"..")) continue;
            swprintf(child, 2048, L"%ls\\%ls", path, d.cFileName);
            SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL);
            if (!(d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) DeleteFileW(child);
            else if (d.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) RemoveDirectoryW(child);
            else remove_tree(child);
        } while (FindNextFileW(h, &d));
        FindClose(h);
    }
    RemoveDirectoryW(path);
    free(child);
}

/* ---- scanning ---- */

typedef struct result {
    dupe_status status;
    dupe_summary sum;
    size_t groups;
    size_t files[8]; /* per group, in the order reported */
    uint32_t physical[8];
    uint64_t size[8];
    char paths[4096]; /* every reported path, one per line */
    dupe_issue_kind last_issue;
    dupe_progress last;
    int cancel_after; /* polls before cancelling; < 0 means never */
} result;

static void on_group(void *user, const dupe_group *g)
{
    result *r = user;
    CHECK(r->groups < 8);
    if (r->groups >= 8) return;
    r->files[r->groups] = g->file_count;
    r->physical[r->groups] = g->physical_count;
    r->size[r->groups] = g->size;
    r->groups++;
    for (size_t i = 0; i < g->file_count; i++) {
        size_t used = strlen(r->paths);
        snprintf(r->paths + used, sizeof r->paths - used, "%s\n", g->files[i].path);
    }
}

static void on_issue(void *user, const dupe_issue *i) { ((result *)user)->last_issue = i->kind; }

static void on_progress(void *user, const dupe_progress *p)
{
    CHECK(p->stage == DUPE_STAGE_WALK || p->bytes_done <= p->bytes_total);
    ((result *)user)->last = *p;
}

static bool should_cancel(void *user)
{
    result *r = user;
    return r->cancel_after >= 0 && r->cancel_after-- == 0;
}

static result scan_with(uint64_t min_size, int cancel_after)
{
    char root[MAX_PATH * 3];
    result r = {0};
    dupe_options options = {min_size};
    dupe_callbacks cb = {&r, on_progress, on_group, on_issue, should_cancel};
    r.cancel_after = cancel_after;
    /* + 4 drops the \\?\ prefix, so the core has to add its own. */
    WideCharToMultiByte(CP_UTF8, 0, g_root + 4, -1, root, sizeof root, NULL, NULL);
    r.status = dupe_scan(root, &options, &cb, &r.sum);
    CHECK(r.sum.groups == r.groups);
    if (r.status == DUPE_OK && r.last.stage == DUPE_STAGE_HASH) {
        CHECK(r.last.bytes_done == r.last.bytes_total);
        CHECK(r.last.files_done == r.last.files_total);
    }
    return r;
}

static result scan(void)
{
    result r = scan_with(0, -1);
    CHECK(r.status == DUPE_OK);
    return r;
}

/* ---- tests ---- */

static void test_contents(void)
{
    begin(L"contents");
    folder(L"sub");
    file(L"a1", 1000, 'a', SAME);
    file(L"sub\\a2", 1000, 'a', SAME);
    file(L"a3", 1000, 'a', SAME);
    file(L"b1", 1000, 'b', SAME); /* same size as the a's, other content */
    file(L"b2", 1000, 'b', SAME);
    file(L"c", 1000, 'a', 500);
    file(L"d", 1001, 'a', SAME);
    file(L"empty1", 0, 0, SAME);
    file(L"empty2", 0, 0, SAME);
    result r = scan();
    CHECK(r.groups == 2);
    CHECK(r.files[0] + r.files[1] == 5);
    CHECK(r.sum.reclaimable == 3000);
    CHECK(r.sum.files == 9 && r.sum.folders == 2 && r.sum.issues == 0);
    CHECK(scan_with(1001, -1).groups == 0);
}

static void test_large(void)
{
    begin(L"large");
    file(L"same1", BIG, 'x', SAME);
    file(L"same2", BIG, 'x', SAME);
    file(L"middle", BIG, 'x', BIG / 2); /* only the full hash can tell */
    file(L"last", BIG, 'x', BIG - 1);
    file(L"small1", 10, 'x', SAME);
    file(L"small2", 10, 'x', SAME);
    file(L"edge1", 128 * 1024, 'x', SAME); /* exactly the two samples */
    file(L"edge2", 128 * 1024, 'x', 65536);
    file(L"over1", 128 * 1024 + 1, 'x', SAME); /* one byte is in neither sample */
    file(L"over2", 128 * 1024 + 1, 'x', 65536);
    result r = scan();
    CHECK(r.groups == 2);
    CHECK(r.size[0] == BIG && r.files[0] == 2); /* largest first */
    CHECK(r.size[1] == 10 && r.files[1] == 2);
    CHECK(strstr(r.paths, "same1") && strstr(r.paths, "same2"));
}

static void test_hard_links(void)
{
    begin(L"links_only");
    file(L"a", BIG, 'h', SAME);
    CHECK(CreateHardLinkW(at(L"b"), at(L"a"), NULL));
    CHECK(scan().groups == 0);

    begin(L"links_and_copy");
    file(L"a", BIG, 'h', SAME);
    file(L"m", BIG, 'h', SAME);
    CHECK(CreateHardLinkW(at(L"z"), at(L"a"), NULL));
    result r = scan();
    CHECK(r.groups == 1 && r.files[0] == 3 && r.physical[0] == 2);
    CHECK(r.sum.reclaimable == BIG);
    CHECK(r.last.bytes_total == 2ull * BIG); /* the linked data is read once */
    const char *a = strstr(r.paths, "\\a\n"), *z = strstr(r.paths, "\\z\n");
    const char *m = strstr(r.paths, "\\m\n");
    CHECK(a && z && m && a < z && z < m); /* links stay together */
}

static void test_junction(void)
{
    begin(L"junction");
    folder(L"real");
    file(L"real\\f", 100, 'j', SAME);
    wchar_t cmd[1024];
    swprintf(cmd, 1024, L"mklink /J \"%ls\\loop\" \"%ls\" >nul", g_root + 4, g_root + 4);
    CHECK(_wsystem(cmd) == 0);
    result r = scan();
    CHECK(r.groups == 0 && r.sum.files == 1 && r.sum.skipped_links == 1);
}

static void test_skipped(void)
{
    begin(L"skipped");
    file(L"local", 100, 's', SAME);
    file(L"cloud", 100, 's', SAME);
    CHECK(SetFileAttributesW(at(L"cloud"), FILE_ATTRIBUTE_OFFLINE));
    folder(L"$RECYCLE.BIN");
    file(L"$RECYCLE.BIN\\old", 100, 's', SAME);
    CHECK(SetFileAttributesW(at(L"$RECYCLE.BIN"), FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM));
    result r = scan();
    CHECK(r.groups == 0 && r.sum.files == 1 && r.sum.skipped_cloud == 1 && r.sum.issues == 0);
}

static void test_names(void)
{
    begin(L"names");
    file(L"\u65e5\u672c\u8a9e \u00e9.txt", 50, 'n', SAME);
    file(L"trailing dot.", 50, 'n', SAME);

    wchar_t deep[600] = L"";
    for (int i = 0; i < 4; i++) { /* well past MAX_PATH */
        for (int k = 0; k < 100; k++) wcscat(deep, L"d");
        folder(deep);
        wcscat(deep, L"\\");
    }
    wcscat(deep, L"f");
    file(deep, 50, 'n', SAME);

    const wchar_t lone[] = {0xD800, L'x', 0}; /* NTFS allows this; UTF-8 does not */
    file(lone, 50, 'n', SAME);

    result r = scan();
    CHECK(r.groups == 1 && r.files[0] == 3);
    CHECK(strstr(r.paths, "\xe6\x97\xa5\xe6\x9c\xac\xe8\xaa\x9e \xc3\xa9.txt"));
    CHECK(strstr(r.paths, "trailing dot.\n"));
    CHECK(r.sum.issues == 1 && r.last_issue == DUPE_ISSUE_NAME);
}

static void test_locked(void)
{
    begin(L"locked");
    file(L"a", 100, 'l', SAME);
    file(L"b", 100, 'l', SAME);
    file(L"c", 100, 'l', SAME);
    HANDLE h = CreateFileW(at(L"b"), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    CHECK(h != INVALID_HANDLE_VALUE);
    result r = scan();
    CHECK(r.groups == 1 && r.files[0] == 2);
    CHECK(r.sum.issues == 1 && r.last_issue == DUPE_ISSUE_OPEN);
    CloseHandle(h);
}

static void test_changed(void)
{
    /* An open writer leaves the size in the folder listing out of date. */
    begin(L"changed");
    file(L"a", 100, 'c', SAME);
    file(L"b", 100, 'c', SAME);
    DWORD n;
    HANDLE h = CreateFileW(at(L"b"), FILE_APPEND_DATA, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0,
                           NULL);
    CHECK(h != INVALID_HANDLE_VALUE && WriteFile(h, "more", 4, &n, NULL));
    CHECK(scan().groups == 0);
    CloseHandle(h);
}

static void test_cancel(void)
{
    begin(L"cancel");
    folder(L"sub");
    file(L"a", BIG, 'k', SAME);
    file(L"sub\\b", BIG, 'k', SAME);
    int polls = 0;
    for (; polls < 100; polls++) { /* stop at every possible point */
        result r = scan_with(0, polls);
        if (r.status == DUPE_OK) break;
        CHECK(r.status == DUPE_CANCELLED);
    }
    CHECK(polls > 8 && polls < 100);
}

/* Many files, so that they really are sampled at the same time. */

typedef struct many {
    DWORD thread;
    size_t groups, issues, sampled;
    size_t cancel_at; /* samples */
} many;

static void many_group(void *user, const dupe_group *g)
{
    many *m = user;
    CHECK(GetCurrentThreadId() == m->thread);
    CHECK(g->file_count == 2 && g->physical_count == 2);
    /* Pairs have the same name in two folders: "...\\1\\n" and "...\\2\\n". */
    const char *a = strrchr(g->files[0].path, '\\'), *b = strrchr(g->files[1].path, '\\');
    CHECK(strcmp(a, b) == 0 && a[-1] == '1' && b[-1] == '2');
    m->groups++;
}

static void many_issue(void *user, const dupe_issue *i)
{
    many *m = user;
    CHECK(GetCurrentThreadId() == m->thread && i->kind == DUPE_ISSUE_OPEN && i->os_error);
    m->issues++;
}

static void many_progress(void *user, const dupe_progress *p)
{
    many *m = user;
    CHECK(GetCurrentThreadId() == m->thread);
    if (p->stage != DUPE_STAGE_SAMPLE) return;
    CHECK(p->files_done >= m->sampled && p->files_done <= p->files_total);
    m->sampled = (size_t)p->files_done;
}

static bool many_cancel(void *user) { return ((many *)user)->sampled >= ((many *)user)->cancel_at; }

static void test_many(void)
{
    enum { PAIRS = 1500, LOCKED = 40 };
    static HANDLE locks[LOCKED];
    wchar_t name[32];
    char root[MAX_PATH * 3];
    begin(L"many");
    folder(L"1");
    folder(L"2");
    for (int i = 0; i < PAIRS; i++) { /* 10 sizes, each content twice */
        for (int f = 1; f <= 2; f++) {
            swprintf(name, 32, L"%d\\%d", f, i);
            file(name, 400 + (size_t)i % 10, (char)('A' + i % 7), (size_t)i / 10);
        }
        if (i < LOCKED) /* the second of the pair */
            locks[i] = CreateFileW(at(name), GENERIC_READ, 0, NULL, OPEN_EXISTING, 0, NULL);
    }
    WideCharToMultiByte(CP_UTF8, 0, g_root + 4, -1, root, sizeof root, NULL, NULL);

    dupe_summary sum;
    for (int round = 0; round < 5; round++) {
        many m = {GetCurrentThreadId(), 0, 0, 0, SIZE_MAX};
        const dupe_callbacks cb = {&m, many_progress, many_group, many_issue, many_cancel};
        CHECK(dupe_scan(root, NULL, &cb, &sum) == DUPE_OK);
        CHECK(m.sampled == 2 * PAIRS && m.issues == LOCKED && m.groups == PAIRS - LOCKED);
        CHECK(sum.issues == LOCKED && sum.groups == PAIRS - LOCKED);

        many c = {GetCurrentThreadId(), 0, 0, 0, 1 + (size_t)round * 500};
        const dupe_callbacks stop = {&c, many_progress, many_group, many_issue, many_cancel};
        CHECK(dupe_scan(root, NULL, &stop, &sum) == DUPE_CANCELLED);
        CHECK(c.groups == 0 && c.sampled == c.cancel_at);
    }
    for (int i = 0; i < LOCKED; i++) CloseHandle(locks[i]);
}

static void test_bad_root(void)
{
    begin(L"bad_root");
    file(L"plain", 10, 'r', SAME);
    CHECK(dupe_scan(NULL, NULL, NULL, NULL) == DUPE_ERR_ARGUMENT);
    CHECK(dupe_scan("", NULL, NULL, NULL) == DUPE_ERR_ARGUMENT);
    wcscat(g_root, L"\\plain");
    CHECK(scan_with(0, -1).status == DUPE_ERR_ROOT); /* a file */
    wcscat(g_root, L"-missing");
    CHECK(scan_with(0, -1).status == DUPE_ERR_ROOT);
}

int main(void)
{
    wchar_t temp[MAX_PATH], full[MAX_PATH];
    GetTempPathW(MAX_PATH, temp);
    GetLongPathNameW(temp, full, MAX_PATH);
    swprintf(g_base, MAX_PATH, L"\\\\?\\%lsdupe-test-%lu", full, GetCurrentProcessId());
    if (!CreateDirectoryW(g_base, NULL)) {
        fprintf(stderr, "cannot create the test folder\n");
        return EXIT_FAILURE;
    }

    test_contents();
    test_large();
    test_hard_links();
    test_junction();
    test_skipped();
    test_names();
    test_locked();
    test_changed();
    test_cancel();
    test_many();
    test_bad_root();

    remove_tree(g_base);
    CHECK(GetFileAttributesW(g_base) == INVALID_FILE_ATTRIBUTES);
    if (!g_failures) printf("all scan tests passed\n");
    return g_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
