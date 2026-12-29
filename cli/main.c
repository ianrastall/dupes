/* Command-line front end for the dupe core. Results go to stdout; progress,
 * skipped files and the summary go to stderr. */
#include "dupe/dupe.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <shellapi.h>

#include <inttypes.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { EXIT_USAGE = 2, EXIT_CANCELLED = 130 };

typedef struct app {
    bool verbose;
    bool live; /* stderr is a console, so show a progress line */
    bool line_shown;
    ULONGLONG last_draw;
} app;

static volatile LONG g_cancel;

static BOOL WINAPI on_ctrl(DWORD type)
{
    if (type != CTRL_C_EVENT && type != CTRL_BREAK_EVENT) return FALSE;
    InterlockedExchange(&g_cancel, 1);
    return TRUE;
}

static bool should_cancel(void *user)
{
    (void)user;
    return InterlockedCompareExchange(&g_cancel, 0, 0) != 0;
}

typedef struct size_text {
    char s[32];
} size_text;

static size_text format_size(uint64_t bytes)
{
    static const char *const units[] = {"KB", "MB", "GB", "TB", "PB"};
    size_text t;
    if (bytes < 1024) {
        snprintf(t.s, sizeof t.s, "%" PRIu64 " bytes", bytes);
        return t;
    }
    double v = (double)bytes / 1024;
    size_t u = 0;
    while (v >= 1024 && u + 1 < sizeof units / sizeof *units) {
        v /= 1024;
        u++;
    }
    snprintf(t.s, sizeof t.s, "%.1f %s", v, units[u]);
    return t;
}

static void clear_line(app *a)
{
    if (!a->line_shown) return;
    fprintf(stderr, "\r%78s\r", "");
    a->line_shown = false;
}

static void on_progress(void *user, const dupe_progress *p)
{
    app *a = user;
    ULONGLONG now = GetTickCount64();
    if (!a->live || now - a->last_draw < 100) return;
    a->last_draw = now;

    char line[160]; /* cut to 78 columns when printed */
    if (p->stage == DUPE_STAGE_WALK) {
        snprintf(line, sizeof line, "Listing: %" PRIu64 " files, %s", p->files_done,
                 format_size(p->bytes_done).s);
    } else {
        double pct = p->bytes_total ? 100.0 * (double)p->bytes_done / (double)p->bytes_total : 100;
        snprintf(line, sizeof line, "%s: %.0f%%, %" PRIu64 " of %" PRIu64 " files, %s of %s",
                 p->stage == DUPE_STAGE_SAMPLE ? "Sampling" : "Hashing", pct, p->files_done,
                 p->files_total, format_size(p->bytes_done).s, format_size(p->bytes_total).s);
    }
    fprintf(stderr, "\r%-78.78s", line);
    fflush(stderr);
    a->line_shown = true;
}

static void on_group(void *user, const dupe_group *g)
{
    clear_line(user);
    printf("%" PRIu32 " copies, %s each, %s reclaimable\n", g->physical_count,
           format_size(g->size).s, format_size(g->reclaimable).s);
    for (size_t i = 0; i < g->file_count; i++) {
        bool link = i && g->files[i].physical == g->files[i - 1].physical;
        printf("  %s%s\n", g->files[i].path, link ? "  (hard link to the file above)" : "");
    }
    printf("\n");
    fflush(stdout);
}

static void on_issue(void *user, const dupe_issue *i)
{
    static const char *const what[] = {
        [DUPE_ISSUE_LIST] = "cannot list folder",
        [DUPE_ISSUE_OPEN] = "cannot open",
        [DUPE_ISSUE_READ] = "cannot read",
        [DUPE_ISSUE_CHANGED] = "changed during the scan",
        [DUPE_ISSUE_NAME] = "contains a name that is not valid Unicode",
    };
    app *a = user;
    if (!a->verbose) return;
    clear_line(a);
    fprintf(stderr, "skipped: %s: %s", i->path, what[i->kind]);
    if (i->os_error) fprintf(stderr, " (Windows error %" PRIu32 ")", i->os_error);
    fputc('\n', stderr);
}

/* Accepts 4096, 64K, 10M, 2G. */
static bool parse_size(const char *text, uint64_t *out)
{
    uint64_t v = 0, scale = 1;
    const char *p = text;
    for (; *p >= '0' && *p <= '9'; p++) {
        uint64_t digit = (uint64_t)(*p - '0');
        if (v > (UINT64_MAX - digit) / 10) return false;
        v = v * 10 + digit;
    }
    if (p == text) return false;
    switch (*p) {
    case 'k': case 'K': scale = 1ull << 10; p++; break;
    case 'm': case 'M': scale = 1ull << 20; p++; break;
    case 'g': case 'G': scale = 1ull << 30; p++; break;
    default: break;
    }
    if (*p || v > UINT64_MAX / scale) return false;
    *out = v * scale;
    return true;
}

static void usage(FILE *to)
{
    fputs("Usage: dupes [options] <folder>\n"
          "Finds files with identical contents. Nothing is modified or deleted.\n\n"
          "  -m, --min-size N   ignore files smaller than N (for example 64K, 10M, 1G)\n"
          "  -v, --verbose      list everything that was skipped because of an error\n"
          "  -h, --help         show this help\n",
          to);
}

static int run(int argc, char **argv)
{
    app a = {.live = _isatty(_fileno(stderr)) != 0};
    dupe_options options = {0};
    const char *root = NULL;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        if (!strcmp(arg, "-h") || !strcmp(arg, "--help")) {
            usage(stdout);
            return EXIT_SUCCESS;
        } else if (!strcmp(arg, "-v") || !strcmp(arg, "--verbose")) {
            a.verbose = true;
        } else if (!strcmp(arg, "-m") || !strcmp(arg, "--min-size")) {
            if (++i >= argc || !parse_size(argv[i], &options.min_size)) {
                fputs("dupes: --min-size needs a size such as 64K or 10M\n", stderr);
                return EXIT_USAGE;
            }
        } else if (arg[0] == '-' || root) {
            fprintf(stderr, "dupes: unexpected argument: %s\n\n", arg);
            usage(stderr);
            return EXIT_USAGE;
        } else {
            root = arg;
        }
    }
    if (!root) {
        usage(stderr);
        return EXIT_USAGE;
    }

    SetConsoleCtrlHandler(on_ctrl, TRUE);
    dupe_callbacks callbacks = {&a, on_progress, on_group, on_issue, should_cancel};
    dupe_summary sum;
    ULONGLONG start = GetTickCount64();
    dupe_status status = dupe_scan(root, &options, &callbacks, &sum);
    double seconds = (double)(GetTickCount64() - start) / 1000;
    clear_line(&a);

    if (status != DUPE_OK && status != DUPE_CANCELLED) {
        fprintf(stderr, "dupes: %s: %s\n", root, dupe_status_text(status));
        return EXIT_FAILURE;
    }
    fprintf(stderr, "%s%" PRIu64 " files (%s) in %" PRIu64 " folders, %.1f s\n",
            status == DUPE_CANCELLED ? "Cancelled; results are incomplete. " : "", sum.files,
            format_size(sum.bytes).s, sum.folders, seconds);
    fprintf(stderr, "%" PRIu64 " duplicate groups, %s reclaimable\n", sum.groups,
            format_size(sum.reclaimable).s);
    if (sum.skipped_links || sum.skipped_cloud)
        fprintf(stderr, "Not followed: %" PRIu64 " links. Not downloaded: %" PRIu64
                        " online-only files.\n", sum.skipped_links, sum.skipped_cloud);
    if (sum.issues)
        fprintf(stderr, "%" PRIu64 " items skipped because of errors%s\n", sum.issues,
                a.verbose ? "" : " (use --verbose to list them)");
    return status == DUPE_CANCELLED ? EXIT_CANCELLED : EXIT_SUCCESS;
}

/* main's argv uses the ANSI code page and would mangle some names, so take the
 * real command line and convert it to UTF-8. */
int main(void)
{
    int argc = 0, code = EXIT_FAILURE;
    wchar_t **wide = CommandLineToArgvW(GetCommandLineW(), &argc);
    char **argv = wide ? calloc((size_t)argc + 1, sizeof *argv) : NULL;
    bool ok = argv != NULL;
    for (int i = 0; ok && i < argc; i++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, NULL, 0, NULL, NULL);
        argv[i] = n > 0 ? malloc((size_t)n) : NULL;
        ok = argv[i] && WideCharToMultiByte(CP_UTF8, 0, wide[i], -1, argv[i], n, NULL, NULL);
    }

    if (ok) {
        UINT old_cp = GetConsoleOutputCP();
        SetConsoleOutputCP(CP_UTF8);
        setvbuf(stdout, NULL, _IOFBF, 1 << 16); /* never split a UTF-8 sequence */
        code = run(argc, argv);
        fflush(stdout);
        if (old_cp) SetConsoleOutputCP(old_cp);
    } else {
        fputs("dupes: out of memory\n", stderr);
    }

    for (int i = 0; argv && i < argc; i++) free(argv[i]);
    free(argv);
    LocalFree(wide);
    return code;
}
