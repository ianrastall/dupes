// Runs real scan sessions over small trees built in a temporary folder.
#include "check.h"
#include "dupes/scan_session.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX // libstdc++ defines it too
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <new>
#include <ranges>
#include <string>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using dupes::ScanError;
using dupes::ScanSession;
using dupes::Update;

// ---- failing allocations on demand, on every thread but the main one ----

static const DWORD g_main_thread = GetCurrentThreadId();
static std::atomic<bool> g_fail_worker_allocations = false;

void *operator new(std::size_t size)
{
    const bool fail = g_fail_worker_allocations && GetCurrentThreadId() != g_main_thread;
    if (void *p = fail ? nullptr : std::malloc(size ? size : 1)) return p;
    throw std::bad_alloc();
}
void operator delete(void *p) noexcept { std::free(p); }
void operator delete(void *p, std::size_t) noexcept { std::free(p); }

// ---- helpers ----

static std::string utf8(const fs::path &path)
{
    const std::u8string s = path.u8string();
    return {s.begin(), s.end()};
}

static fs::path make_folder(const fs::path &base, const char *name)
{
    fs::create_directories(base / name);
    return base / name;
}

static void write(const fs::path &path, std::size_t size, char fill)
{
    std::ofstream(path, std::ios::binary) << std::string(size, fill);
    CHECK(fs::file_size(path) == size);
}

// A huge file that takes no disk space but a while to hash.
static void write_sparse(const fs::path &path, LONGLONG size)
{
    HANDLE h = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    DWORD n = 0;
    LARGE_INTEGER end;
    end.QuadPart = size;
    // Without the sparse flag this would really use the space, so stop there.
    const bool sparse = DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &n, nullptr);
    CHECK(sparse && SetFilePointerEx(h, end, nullptr, FILE_BEGIN) && SetEndOfFile(h));
    CloseHandle(h);
}

// Polls into `all` until done(all) is true; false after 30 seconds.
template <typename Done>
static bool poll_until(ScanSession &session, Update &all, Done done)
{
    const auto deadline = std::chrono::steady_clock::now() + 30s;
    while (std::chrono::steady_clock::now() < deadline) {
        Update u = session.poll();
        if (u.progress) all.progress = u.progress;
        std::ranges::move(u.groups, std::back_inserter(all.groups));
        std::ranges::move(u.issues, std::back_inserter(all.issues));
        if (u.finished) {
            CHECK(!all.finished);
            all.finished = u.finished;
        }
        if (done(all)) return true;
        std::this_thread::sleep_for(2ms);
    }
    return false;
}

static Update finish(ScanSession &session)
{
    Update all;
    CHECK(poll_until(session, all, [](const Update &u) { return u.finished.has_value(); }));
    if (!all.finished) all.finished = std::unexpected(ScanError::invalid_argument);
    return all;
}

static Update scan(std::string root, std::uint64_t min_size = 1)
{
    ScanSession session({std::move(root), min_size});
    return finish(session);
}

static bool fails_with(const Update &u, ScanError error)
{
    return !u.finished->has_value() && u.finished->error() == error;
}

// ---- tests ----

static void test_results(const fs::path &base)
{
    const fs::path dir = make_folder(base, "results");
    write(dir / "a1", 3000, 'a');
    write(dir / "m2", 3000, 'a');
    write(dir / L"\u65e5\u672c", 200, 'b');
    write(dir / "b2", 200, 'b');
    write(dir / "alone", 3000, 'c');
    fs::create_hard_link(dir / "a1", dir / "z1");

    ScanSession session({utf8(dir)});
    const Update u = finish(session);
    CHECK(u.finished->has_value());
    CHECK(u.groups.size() == 2);
    if (!u.finished->has_value() || u.groups.size() != 2) return;
    const dupes::ScanOutcome &outcome = **u.finished;
    CHECK(!outcome.cancelled);
    CHECK(outcome.summary.files == 6 && outcome.summary.groups == 2);
    CHECK(outcome.summary.reclaimable == 3200);
    CHECK(u.issues.empty());
    CHECK(u.progress && u.progress->bytes_done == u.progress->bytes_total);

    const dupes::Group &a = u.groups[0], &b = u.groups[1];
    CHECK(a.size == 3000 && a.physical_count == 2 && a.reclaimable == 3000);
    CHECK(a.files.size() == 3);
    CHECK(a.files[0].path == utf8(dir / "a1") && a.files[1].path == utf8(dir / "z1"));
    CHECK(a.files[2].path == utf8(dir / "m2"));
    CHECK(a.files[0].physical == a.files[1].physical && a.files[0].id == a.files[1].id);
    CHECK(a.files[0].physical != a.files[2].physical && a.files[0].id != a.files[2].id);
    CHECK(a.files[0].id && a.files[0].mtime > 0);
    CHECK(a.digest != b.digest && a.digest != decltype(a.digest){});
    CHECK(b.size == 200 && b.files.size() == 2);
    CHECK(b.files[1].path == utf8(dir / L"\u65e5\u672c"));

    const Update after = session.poll(); // everything is delivered only once
    CHECK(!after.progress && after.groups.empty() && after.issues.empty() && !after.finished);

    CHECK(scan(utf8(dir), 3000).groups.size() == 1);
}

static void test_issues(const fs::path &base)
{
    const fs::path dir = make_folder(base, "issues");
    for (const char *name : {"a", "b", "locked"}) write(dir / name, 100, 'i');
    HANDLE h = CreateFileW((dir / "locked").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0,
                           nullptr);
    CHECK(h != INVALID_HANDLE_VALUE);
    const Update u = scan(utf8(dir));
    CloseHandle(h);
    CHECK(u.finished->has_value() && u.groups.size() == 1); // one bad file is no failure
    CHECK(u.issues.size() == 1);
    if (u.issues.empty()) return;
    CHECK(u.issues[0].kind == DUPE_ISSUE_OPEN && u.issues[0].path == utf8(dir / "locked"));
    CHECK(u.issues[0].os_error == ERROR_SHARING_VIOLATION);
}

static void test_errors(const fs::path &base)
{
    const fs::path dir = make_folder(base, "errors");
    write(dir / "a", 100, 'e');
    write(dir / "b", 100, 'e');
    CHECK(fails_with(scan(""), ScanError::invalid_argument));
    CHECK(fails_with(scan(utf8(dir) + '\0' + "x"), ScanError::invalid_argument));
    CHECK(fails_with(scan(utf8(dir / "missing")), ScanError::unreadable_root));
    CHECK(fails_with(scan(utf8(dir / "a")), ScanError::unreadable_root));

    g_fail_worker_allocations = true;
    const Update u = scan(utf8(dir));
    g_fail_worker_allocations = false;
    CHECK(fails_with(u, ScanError::out_of_memory) && u.groups.empty());
    CHECK(scan(utf8(dir)).groups.size() == 1);
}

static void test_cancel(const fs::path &base)
{
    const fs::path dir = make_folder(base, "cancel");
    write_sparse(dir / "huge1", 64LL << 30); // far too much to finish first
    write_sparse(dir / "huge2", 64LL << 30);
    const auto hashing = [](const Update &u) {
        return u.progress && u.progress->stage == DUPE_STAGE_HASH && u.progress->bytes_done > 0;
    };
    {
        ScanSession session({utf8(dir)});
        Update started;
        CHECK(poll_until(session, started, hashing));
        CHECK(!started.finished);
        session.cancel();
        session.cancel(); // harmless
        const Update u = finish(session);
        CHECK(u.finished->has_value() && (*u.finished)->cancelled && u.groups.empty());
        CHECK((*u.finished)->summary.files == 2);
    }
    {
        ScanSession session({utf8(dir)});
        Update started;
        CHECK(poll_until(session, started, hashing));
        const auto before = std::chrono::steady_clock::now();
        {
            const ScanSession other({utf8(dir)}); // destroyed while running
        }
        CHECK(std::chrono::steady_clock::now() - before < 10s);
        CHECK(!session.poll().finished); // and its neighbour carries on
    } // so is this one
}

static void test_finished_then_cancelled(const fs::path &base)
{
    const fs::path dir = make_folder(base, "late");
    write(dir / "a", 100, 'l');
    ScanSession session({utf8(dir)});
    const Update u = finish(session);
    session.cancel();
    CHECK(u.finished->has_value() && !(*u.finished)->cancelled);
    CHECK(!session.poll().finished);
}

int main()
{
    const fs::path base =
        fs::temp_directory_path() / ("dupes-engine-test-" + std::to_string(GetCurrentProcessId()));
    CHECK(fs::create_directory(base));

    test_results(base);
    test_issues(base);
    test_errors(base);
    test_cancel(base);
    test_finished_then_cancelled(base);

    std::error_code ignored;
    fs::remove_all(base, ignored);
    CHECK(!fs::exists(base));
    if (!g_failures) std::puts("all engine tests passed");
    return g_failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
