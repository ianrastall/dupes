#include "platform.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <process.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

/* Longest name is 255 UTF-16 units, each at most 3 bytes in UTF-8. */
#define NAME_UTF8_MAX (MAX_PATH * 3 + 1)

struct plat_dir {
    HANDLE find;
    WIN32_FIND_DATAW data;
    bool pending; /* data holds an entry that has not been returned yet */
    char name[NAME_UTF8_MAX];
};

struct plat_file {
    HANDLE handle;
};

struct plat_thread {
    HANDLE handle;
    void (*run)(void *arg);
    void *arg;
};

struct plat_monitor {
    SRWLOCK lock;
    CONDITION_VARIABLE changed;
};

static wchar_t *to_wide(const char *s, uint32_t *err)
{
    int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, NULL, 0);
    if (n <= 0) {
        *err = GetLastError();
        return NULL;
    }
    wchar_t *w = malloc((size_t)n * sizeof *w);
    if (!w) {
        *err = ERROR_NOT_ENOUGH_MEMORY;
        return NULL;
    }
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s, -1, w, n);
    return w;
}

/* Turns an absolute path into its \\?\ form, which lifts the MAX_PATH limit and
 * keeps names with trailing dots or spaces intact. Appends suffix. */
static wchar_t *to_native(const char *path, const wchar_t *suffix, uint32_t *err)
{
    wchar_t *w = to_wide(path, err);
    if (!w) return NULL;

    const wchar_t *prefix = L"\\\\?\\", *rest = w;
    if (wcsncmp(w, L"\\\\?\\", 4) == 0 || wcsncmp(w, L"\\\\.\\", 4) == 0) {
        prefix = L"";
    } else if (wcsncmp(w, L"\\\\", 2) == 0) {
        prefix = L"\\\\?\\UNC\\";
        rest = w + 2;
    }

    size_t p = wcslen(prefix), r = wcslen(rest), s = wcslen(suffix);
    wchar_t *out = malloc((p + r + s + 1) * sizeof *out);
    if (out) {
        memcpy(out, prefix, p * sizeof *out);
        memcpy(out + p, rest, r * sizeof *out);
        memcpy(out + p + r, suffix, (s + 1) * sizeof *out);
    } else {
        *err = ERROR_NOT_ENOUGH_MEMORY;
    }
    free(w);
    return out;
}

char *plat_absolute(const char *path, uint32_t *err)
{
    *err = 0;
    wchar_t *w = to_wide(path, err);
    if (!w) return NULL;

    char *out = NULL;
    wchar_t *full = NULL;
    DWORD n = GetFullPathNameW(w, 0, NULL, NULL);
    if (n) full = malloc(n * sizeof *full);
    if (full) {
        DWORD got = GetFullPathNameW(w, n, full, NULL);
        int bytes = got && got < n ? WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, full, -1,
                                                         NULL, 0, NULL, NULL)
                                   : 0;
        if (bytes > 0) out = malloc((size_t)bytes);
        if (out) WideCharToMultiByte(CP_UTF8, 0, full, -1, out, bytes, NULL, NULL);
    }
    if (!out) {
        *err = GetLastError();
        if (!*err) *err = ERROR_INVALID_NAME;
    }
    free(full);
    free(w);
    return out;
}

plat_dir *plat_dir_open(const char *path, uint32_t *err)
{
    *err = 0;
    size_t len = strlen(path);
    bool slash = len && (path[len - 1] == '\\' || path[len - 1] == '/');
    wchar_t *pattern = to_native(path, slash ? L"*" : L"\\*", err);
    if (!pattern) return NULL;

    plat_dir *dir = malloc(sizeof *dir);
    if (!dir) {
        *err = ERROR_NOT_ENOUGH_MEMORY;
        free(pattern);
        return NULL;
    }
    dir->pending = true;
    dir->find = FindFirstFileExW(pattern, FindExInfoBasic, &dir->data, FindExSearchNameMatch, NULL,
                                 FIND_FIRST_EX_LARGE_FETCH);
    if (dir->find == INVALID_HANDLE_VALUE) {
        *err = GetLastError();
        if (*err == ERROR_FILE_NOT_FOUND) { /* an empty drive: no "." entry */
            *err = 0;
            dir->pending = false;
        } else {
            free(dir);
            dir = NULL;
        }
    }
    free(pattern);
    return dir;
}

static plat_kind classify(const WIN32_FIND_DATAW *d)
{
    const DWORD attr = d->dwFileAttributes;

    /* OneDrive entries are reparse points too, but not name surrogates. */
    if ((attr & FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(d->dwReserved0))
        return PLAT_LINK;

    if (attr & FILE_ATTRIBUTE_DIRECTORY) {
        const DWORD protect = FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM;
        if ((attr & protect) == protect &&
            (_wcsicmp(d->cFileName, L"$RECYCLE.BIN") == 0 ||
             _wcsicmp(d->cFileName, L"System Volume Information") == 0))
            return PLAT_IGNORED;
        return PLAT_DIR;
    }
    if (attr & (FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN |
                FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS))
        return PLAT_CLOUD;
    return PLAT_FILE;
}

bool plat_dir_next(plat_dir *dir, plat_entry *entry, uint32_t *err)
{
    *err = 0;
    for (;;) {
        if (dir->find == INVALID_HANDLE_VALUE) return false;
        if (!dir->pending && !FindNextFileW(dir->find, &dir->data)) {
            DWORD e = GetLastError();
            if (e != ERROR_NO_MORE_FILES) *err = e;
            return false;
        }
        dir->pending = false;

        const WIN32_FIND_DATAW *d = &dir->data;
        if (wcscmp(d->cFileName, L".") == 0 || wcscmp(d->cFileName, L"..") == 0) continue;

        entry->kind = classify(d);
        entry->size = (uint64_t)d->nFileSizeHigh << 32 | d->nFileSizeLow;
        entry->name = dir->name;
        if (!WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, d->cFileName, -1, dir->name,
                                 sizeof dir->name, NULL, NULL)) {
            entry->kind = PLAT_BAD_NAME;
            entry->name = "";
        }
        return true;
    }
}

void plat_dir_close(plat_dir *dir)
{
    if (!dir) return;
    if (dir->find != INVALID_HANDLE_VALUE) FindClose(dir->find);
    free(dir);
}

plat_file *plat_file_open(const char *path, uint32_t *err)
{
    *err = 0;
    wchar_t *native = to_native(path, L"", err);
    if (!native) return NULL;

    /* Share everything, so a scan never gets in another program's way. */
    HANDLE h = CreateFileW(native, GENERIC_READ,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL,
                           OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN | FILE_FLAG_OPEN_NO_RECALL,
                           NULL);
    if (h == INVALID_HANDLE_VALUE) *err = GetLastError();
    free(native);
    if (h == INVALID_HANDLE_VALUE) return NULL;

    plat_file *file = malloc(sizeof *file);
    if (!file) {
        *err = ERROR_NOT_ENOUGH_MEMORY;
        CloseHandle(h);
        return NULL;
    }
    file->handle = h;
    return file;
}

bool plat_file_info(plat_file *file, plat_info *info, uint32_t *err)
{
    BY_HANDLE_FILE_INFORMATION b;
    FILE_ID_INFO id;
    *err = 0;
    if (!GetFileInformationByHandle(file->handle, &b)) {
        *err = GetLastError();
        return false;
    }
    memset(info, 0, sizeof *info);
    info->size = (uint64_t)b.nFileSizeHigh << 32 | b.nFileSizeLow;
    info->mtime = (int64_t)((uint64_t)b.ftLastWriteTime.dwHighDateTime << 32 |
                            b.ftLastWriteTime.dwLowDateTime);

    /* Prefer the 128-bit ID: ReFS does not fit in 64 bits. */
    if (GetFileInformationByHandleEx(file->handle, FileIdInfo, &id, sizeof id)) {
        info->volume = id.VolumeSerialNumber;
        memcpy(info->id, &id.FileId, sizeof info->id);
    } else {
        info->volume = b.dwVolumeSerialNumber;
        memcpy(info->id, &b.nFileIndexLow, 4);
        memcpy(info->id + 4, &b.nFileIndexHigh, 4);
    }
    for (size_t i = 0; i < sizeof info->id; i++)
        if (info->id[i]) info->has_id = true;
    return true;
}

bool plat_file_read(plat_file *file, uint64_t offset, void *buf, uint32_t len, uint32_t *got,
                    uint32_t *err)
{
    OVERLAPPED at = {0};
    DWORD n = 0;
    at.Offset = (DWORD)offset;
    at.OffsetHigh = (DWORD)(offset >> 32);
    *err = 0;
    *got = 0;
    if (!ReadFile(file->handle, buf, len, &n, &at)) {
        DWORD e = GetLastError();
        if (e != ERROR_HANDLE_EOF) {
            *err = e;
            return false;
        }
    }
    *got = n;
    return true;
}

void plat_file_close(plat_file *file)
{
    if (!file) return;
    CloseHandle(file->handle);
    free(file);
}

static unsigned __stdcall thread_main(void *arg)
{
    const plat_thread *thread = arg;
    thread->run(thread->arg);
    return 0;
}

plat_thread *plat_thread_start(void (*run)(void *arg), void *arg)
{
    plat_thread *thread = malloc(sizeof *thread);
    if (!thread) return NULL;
    thread->run = run;
    thread->arg = arg;
    thread->handle = (HANDLE)_beginthreadex(NULL, 0, thread_main, thread, 0, NULL);
    if (thread->handle) return thread;
    free(thread);
    return NULL;
}

void plat_thread_join(plat_thread *thread)
{
    WaitForSingleObject(thread->handle, INFINITE);
    CloseHandle(thread->handle);
    free(thread);
}

plat_monitor *plat_monitor_new(void)
{
    plat_monitor *m = malloc(sizeof *m);
    if (!m) return NULL;
    InitializeSRWLock(&m->lock);
    InitializeConditionVariable(&m->changed);
    return m;
}

void plat_monitor_enter(plat_monitor *m) { AcquireSRWLockExclusive(&m->lock); }

void plat_monitor_leave(plat_monitor *m) { ReleaseSRWLockExclusive(&m->lock); }

void plat_monitor_wait(plat_monitor *m, uint32_t milliseconds)
{
    SleepConditionVariableSRW(&m->changed, &m->lock, milliseconds, 0);
}

void plat_monitor_wake(plat_monitor *m) { WakeConditionVariable(&m->changed); }
