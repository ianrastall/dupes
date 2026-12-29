// Tests what may be selected, and that recycling never loses the last copy or
// deletes for good. Works on files made in a temporary folder only. Those that
// reach the real Recycle Bin are removed from it again, by their exact paths.
#include "check.h"
#include "dupes/recycle_session.hpp"
#include "dupes/results.hpp"
#include "dupes/scan_session.hpp"
#include "one_by_one.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winioctl.h>

#include <atomic>
#include <chrono>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>
#include <new>
#include <random>
#include <string>

namespace fs = std::filesystem;
using namespace std::chrono_literals;
using namespace dupes;

// ---- helpers ----

static std::string utf8(const fs::path &path)
{
    const std::u8string s = path.u8string();
    return {s.begin(), s.end()};
}

static fs::path from_utf8(const std::string &s) { return fs::path(std::u8string(s.begin(), s.end())); }

static fs::path make_folder(const fs::path &base, const char *name)
{
    fs::create_directories(base / name);
    return base / name;
}

static void write(const fs::path &path, const std::string &content)
{
    std::ofstream(path, std::ios::binary) << content;
}

static std::string read(const fs::path &path)
{
    std::ifstream in(path, std::ios::binary);
    return {std::istreambuf_iterator<char>(in), {}};
}

static std::vector<Group> scan(const fs::path &root)
{
    ScanSession session({utf8(root), 1});
    std::vector<Group> groups;
    for (const auto deadline = std::chrono::steady_clock::now() + 30s;
         std::chrono::steady_clock::now() < deadline; std::this_thread::sleep_for(1ms)) {
        Update u = session.poll();
        std::ranges::move(u.groups, std::back_inserter(groups));
        if (u.finished) return groups;
    }
    const bool scan_finished = false;
    CHECK(scan_finished);
    return groups;
}

struct Run {
    std::vector<RecycleReport> reports;
    std::optional<RecycleEnd> end;
};

static Run finish(RecycleSession &session)
{
    Run all;
    for (const auto deadline = std::chrono::steady_clock::now() + 30s;
         std::chrono::steady_clock::now() < deadline && !all.end; std::this_thread::sleep_for(1ms)) {
        RecycleUpdate u = session.poll();
        all.reports.insert(all.reports.end(), u.reports.begin(), u.reports.end());
        all.end = u.finished;
    }
    CHECK(all.end.has_value());
    return all;
}

// Stands in for the Recycle Bin: notes what it was asked for, and removes it.
struct FakeBin {
    std::vector<std::string> asked;
    RecycleResult operator()(const std::string &path)
    {
        asked.push_back(path);
        fs::remove(from_utf8(path));
        return {RecycleStatus::recycled, "bin"};
    }
};

static Run run(std::vector<RecycleJob> jobs, FakeBin &bin)
{
    RecycleSession session(std::move(jobs), one_by_one(std::ref(bin)));
    return finish(session);
}

static bool nothing_protected(std::string_view) { return false; }

static Group make_group(std::uint64_t size, std::vector<std::uint32_t> physical)
{
    Group g;
    g.size = size;
    for (std::size_t i = 0; i < physical.size(); ++i)
        g.files.push_back({"C:\\data\\" + std::to_string(i), static_cast<std::int64_t>(i),
                           std::nullopt, physical[i]});
    g.physical_count = physical.back() + 1;
    g.reclaimable = size * (g.physical_count - 1);
    return g;
}

// ---- selection ----

static void test_selection()
{
    Results r(nothing_protected);
    r.append({make_group(100, {0, 1, 2}), make_group(10, {0, 0, 1})}); // the second has a hard link
    for (std::size_t g = 0; g < 2; ++g)
        for (std::size_t f = 0; f < 3; ++f) CHECK(!r.selected(g, f) && r.can_select(g, f));
    CHECK(r.selected_files() == 0 && r.jobs().empty());

    CHECK(r.select(0, 0, true) && r.select(0, 2, true));
    CHECK(r.selected_files() == 2 && r.selected_bytes() == 200);
    CHECK(!r.can_select(0, 1) && !r.select(0, 1, true) && !r.selected(0, 1)); // the last one
    CHECK(r.select(0, 0, true) && r.selected_files() == 2);                   // again: no change
    CHECK(r.select(0, 0, false) && r.can_select(0, 1));

    r.clear_selection();
    CHECK(r.select(1, 0, true) && r.selected_bytes() == 0); // the other link still holds it
    CHECK(r.select(1, 1, true) && r.selected_bytes() == 10);
    CHECK(!r.can_select(1, 2));

    r.select_all_but(Keep::newest);
    CHECK(r.selected(0, 0) && r.selected(0, 1) && !r.selected(0, 2));
    CHECK(r.selected(1, 0) && r.selected(1, 1) && !r.selected(1, 2));
    CHECK(r.selected_files() == 4 && r.selected_bytes() == 210);
    r.select_all_but(Keep::oldest);
    CHECK(!r.selected(0, 0) && r.selected(0, 1) && r.selected(0, 2));
    CHECK(!r.selected(1, 0) && !r.selected(1, 1) && r.selected(1, 2)); // keeps both links

    const std::vector<RecycleJob> jobs = r.jobs();
    CHECK(jobs.size() == 2 && jobs[0].keep.size() == 1 && jobs[0].targets.size() == 2);
    CHECK(jobs[1].size == 10 && jobs[1].keep.size() == 2 && jobs[1].targets[0].file == 2);
}

static void test_protected_selection()
{
    Results r([](std::string_view p) { return p.ends_with("0") || p.ends_with("1"); });
    r.append({make_group(1, {0, 1, 2, 3})});
    CHECK(r.note(0, 0) == FileNote::protected_file && !r.can_select(0, 0) && !r.select(0, 0, true));
    CHECK(r.select(0, 2, true) && r.select(0, 3, true)); // protected ones are the copies that stay
    r.select_all_but(Keep::newest);
    CHECK(!r.selected(0, 0) && !r.selected(0, 1) && r.selected(0, 2) && !r.selected(0, 3));
}

static void test_apply()
{
    Results r(nothing_protected);
    r.append({make_group(100, {0, 1, 2}), make_group(10, {0, 1}), make_group(1, {0, 0, 1, 2})});
    r.select_all_but(Keep::newest);

    // One of three gone; the pair is settled; only one link of the third gone.
    CHECK(r.apply({{0, 0, RecycleStatus::recycled},
                   {1, 0, RecycleStatus::recycled},
                   {2, 0, RecycleStatus::recycled}}) == 110);
    CHECK(r.selected_files() == 0 && r.selected_bytes() == 0);
    CHECK(r.groups().size() == 2);
    CHECK(r.groups()[0].files.size() == 2 && r.groups()[0].reclaimable == 100);
    CHECK(r.groups()[0].files[0].path == "C:\\data\\1");
    CHECK(r.groups()[1].files.size() == 3 && r.groups()[1].physical_count == 3);
    CHECK(r.groups()[1].reclaimable == 2);

    // A changed file is no copy, so in a pair the other one has to stay.
    CHECK(r.apply({{0, 0, RecycleStatus::changed}}) == 0);
    CHECK(r.note(0, 0) == FileNote::changed && !r.can_select(0, 0) && !r.can_select(0, 1));
    r.select_all_but(Keep::oldest);
    CHECK(!r.selected(0, 0) && !r.selected(0, 1));

    // One that cannot be recycled is still a copy.
    CHECK(r.apply({{1, 0, RecycleStatus::not_recyclable}}) == 0);
    CHECK(!r.can_select(1, 0) && r.select(1, 1, true) && r.select(1, 2, true));

    // No copy left: none of those meant to stay counts as one from now on.
    r.clear_selection();
    CHECK(r.select(1, 1, true));
    CHECK(r.apply({{1, 1, RecycleStatus::no_copy_left}}) == 0);
    CHECK(r.note(1, 0) == FileNote::not_recyclable || r.note(1, 0) == FileNote::changed);
    CHECK(r.note(1, 2) == FileNote::changed && !r.can_select(1, 1));
}

// Whatever is done in whatever order, each group keeps a copy that is still
// good, and the totals agree with a plain recount.
static void test_random_selections()
{
    std::mt19937 rng(20261229);
    const auto below = [&](std::size_t n) { return static_cast<std::size_t>(rng() % n); };
    for (int round = 0; round < 300; ++round) {
        Results r([&](std::string_view) { return below(8) == 0; });
        std::vector<Group> groups;
        for (std::size_t g = 0; g < 1 + below(5); ++g) {
            std::vector<std::uint32_t> physical{0};
            for (std::size_t f = 0; f < 1 + below(5); ++f)
                physical.push_back(physical.back() + (below(3) != 0));
            if (physical.back() == 0) physical.push_back(1);
            groups.push_back(make_group(1 + below(1000), physical));
        }
        r.append(std::move(groups));

        for (int step = 0; step < 60 && !r.groups().empty(); ++step) {
            const std::size_t g = below(r.groups().size()), f = below(r.groups()[g].files.size());
            switch (below(12)) {
            case 0: r.select_all_but(below(2) ? Keep::newest : Keep::oldest); break;
            case 1: r.clear_selection(); break;
            case 2: {
                std::vector<RecycleReport> reports;
                for (const RecycleJob &job : r.jobs())
                    for (const auto &t : job.targets)
                        if (below(3) == 0)
                            reports.push_back({job.group, t.file, static_cast<RecycleStatus>(below(6))});
                r.apply(reports);
                CHECK(r.selected_files() == 0);
                break;
            }
            default: {
                const bool could = r.can_select(g, f), on = below(4) != 0;
                CHECK(r.select(g, f, on) == (!on || could));
            }
            }

            std::uint64_t files = 0, bytes = 0;
            for (std::size_t i = 0; i < r.groups().size(); ++i) {
                const Group &group = r.groups()[i];
                CHECK(group.physical_count >= 2);
                std::map<std::uint32_t, bool> all;
                bool any = false, stays = false;
                for (std::size_t j = 0; j < group.files.size(); ++j) {
                    const bool selected = r.selected(i, j);
                    files += selected;
                    any = any || selected;
                    stays = stays || (!selected && r.note(i, j) != FileNote::changed);
                    CHECK(!selected || r.note(i, j) == FileNote::none);
                    const auto [it, first] = all.try_emplace(group.files[j].physical, selected);
                    if (!first) it->second = it->second && selected;
                }
                CHECK(stays || !any);
                for (const auto &[physical, gone] : all) bytes += gone ? group.size : 0;
            }
            CHECK(files == r.selected_files() && bytes == r.selected_bytes());
            for (const RecycleJob &job : r.jobs()) CHECK(!job.keep.empty());
        }
    }
}

// ---- checks right before recycling, with a stand-in for the bin ----

// Three equal files a, b, c, of which a and b are to be recycled.
struct Trio {
    fs::path dir;
    std::vector<RecycleJob> jobs;

    Trio(const fs::path &base, const char *name) : dir(make_folder(base, name))
    {
        for (const char *f : {"a", "b", "c"}) write(dir / f, "same content");
        Results r(nothing_protected);
        r.append(scan(dir));
        CHECK(r.groups().size() == 1 && r.select(0, 0, true) && r.select(0, 1, true));
        jobs = r.jobs();
    }
};

// Replaces the content but restores the size and time, as some tools do.
static void replace_keeping_time(const fs::path &path)
{
    const auto time = fs::last_write_time(path);
    write(path.parent_path() / "new", "SAME CONTENT");
    fs::last_write_time(path.parent_path() / "new", time);
    fs::rename(path.parent_path() / "new", path);
}

static void test_rechecks(const fs::path &base)
{
    {
        const Trio t(base, "fine");
        FakeBin bin;
        const Run result = run(t.jobs, bin);
        CHECK(result.end == RecycleEnd::completed && result.reports.size() == 2);
        CHECK(bin.asked.size() == 2 && read(t.dir / "c") == "same content");
    }
    {
        const Trio t(base, "target edited");
        write(t.dir / "a", "other, longer content");
        FakeBin bin;
        const Run result = run(t.jobs, bin);
        CHECK(result.end == RecycleEnd::completed && result.reports.size() == 2);
        CHECK(result.reports[0].status == RecycleStatus::changed);
        CHECK(result.reports[1].status == RecycleStatus::recycled); // carries on
        CHECK(fs::exists(t.dir / "a"));
    }
    {
        const Trio t(base, "target replaced");
        replace_keeping_time(t.dir / "a");
        FakeBin bin;
        CHECK(run(t.jobs, bin).reports[0].status == RecycleStatus::changed);
        CHECK(read(t.dir / "a") == "SAME CONTENT");
    }
    {
        const Trio t(base, "target missing");
        fs::remove(t.dir / "a");
        FakeBin bin;
        CHECK(run(t.jobs, bin).reports[0].status == RecycleStatus::changed && bin.asked.size() == 1);
    }
    for (const char *how : {"kept edited", "kept replaced", "kept missing", "kept locked"}) {
        const Trio t(base, how);
        HANDLE lock = INVALID_HANDLE_VALUE;
        const std::string_view what = how;
        if (what == "kept edited") write(t.dir / "c", "other");
        if (what == "kept replaced") replace_keeping_time(t.dir / "c");
        if (what == "kept missing") fs::remove(t.dir / "c");
        if (what == "kept locked") {
            lock = CreateFileW((t.dir / "c").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
            CHECK(lock != INVALID_HANDLE_VALUE);
        }
        FakeBin bin;
        const Run result = run(t.jobs, bin);
        CHECK(result.reports.size() == 2 && bin.asked.empty());
        for (const RecycleReport &r : result.reports) CHECK(r.status == RecycleStatus::no_copy_left);
        CHECK(fs::exists(t.dir / "a") && fs::exists(t.dir / "b"));
        if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    }
    {
        // The kept file goes away between the two targets.
        const Trio t(base, "kept vanishes");
        int calls = 0;
        RecycleSession session(t.jobs, one_by_one([&](const std::string &path) -> RecycleResult {
            ++calls;
            fs::remove(from_utf8(path));
            fs::remove(t.dir / "c");
            return {RecycleStatus::recycled, "bin"};
        }));
        const Run result = finish(session);
        CHECK(calls == 1 && result.reports.size() == 2);
        CHECK(result.reports[1].status == RecycleStatus::no_copy_left && fs::exists(t.dir / "b"));
    }
    {
        Trio t(base, "own copy"); // a file never counts as its own copy
        t.jobs[0].targets.resize(1);
        t.jobs[0].keep = {t.jobs[0].targets[0].info};
        FakeBin bin;
        CHECK(run(t.jobs, bin).reports[0].status == RecycleStatus::no_copy_left && bin.asked.empty());
    }
}

static void test_stopping(const fs::path &base)
{
    for (const RecycleStatus status : {RecycleStatus::not_recyclable, RecycleStatus::failed,
                                       RecycleStatus::protected_file}) {
        const Trio t(base, "refused");
        RecycleSession session(t.jobs, one_by_one([&](const std::string &) { return RecycleResult{status, {}}; }));
        const Run result = finish(session);
        CHECK(result.end == RecycleEnd::completed && result.reports.size() == 2); // skips it
        CHECK(result.reports[0].status == status);
    }
    {
        const Trio t(base, "cancelled");
        std::atomic<bool> started = false, go_on = false;
        RecycleSession session(t.jobs, one_by_one([&](const std::string &path) {
            started = true;
            while (!go_on) std::this_thread::sleep_for(1ms);
            fs::remove(from_utf8(path));
            return RecycleResult{RecycleStatus::recycled, "bin"};
        }));
        while (!started) std::this_thread::sleep_for(1ms);
        session.cancel();
        go_on = true;
        const Run result = finish(session);
        CHECK(result.end == RecycleEnd::cancelled && result.reports.size() == 1); // reported
        CHECK(!fs::exists(t.dir / "a") && fs::exists(t.dir / "b"));
    }
    {
        const Trio t(base, "out of memory");
        int calls = 0;
        RecycleSession session(t.jobs, one_by_one([&](const std::string &) -> RecycleResult {
            if (++calls == 2) throw std::bad_alloc();
            return {RecycleStatus::recycled, "bin"};
        }));
        const Run result = finish(session);
        CHECK(result.end == RecycleEnd::out_of_memory && result.reports.size() == 1);
    }
}

// ---- the real Recycle Bin ----

// Removes a file this test put in the bin, together with its record there.
static void remove_from_bin(const std::string &bin_path)
{
    const fs::path path = from_utf8(bin_path);
    std::wstring name = path.filename().wstring();
    const bool in_bin = name.starts_with(L"$R") && (bin_path.find("$Recycle.Bin") != std::string::npos ||
                                                    bin_path.find("$RECYCLE.BIN") != std::string::npos);
    CHECK(in_bin);
    if (!in_bin) return;
    fs::remove(path);
    name[1] = L'I';
    fs::remove(path.parent_path() / name);
}

static void test_real_bin(const fs::path &base)
{
    const fs::path dir = make_folder(base, "real");
    write(dir / "plain.txt", "to the bin");
    write(dir / L"\x65e5\x672c & 'q' %TEMP%.txt", "to the bin");
    write(dir / "read-only.txt", "to the bin");
    SetFileAttributesW((dir / "read-only.txt").c_str(), FILE_ATTRIBUTE_READONLY);
    std::vector<fs::path> files;
    for (const auto &entry : fs::directory_iterator(dir)) files.push_back(entry.path());
    CHECK(files.size() == 3);
    for (const fs::path &file : files) {
        const RecycleResult result = recycle_file(utf8(file));
        CHECK(result.status == RecycleStatus::recycled && !fs::exists(file));
        if (result.status != RecycleStatus::recycled) continue;
        const fs::path in_bin = from_utf8(result.bin_path);
        CHECK(read(in_bin) == "to the bin"); // so it can be restored
        SetFileAttributesW(in_bin.c_str(), FILE_ATTRIBUTE_NORMAL);
        remove_from_bin(result.bin_path);
        CHECK(!fs::exists(in_bin));
    }

    // In use without sharing, and missing.
    write(dir / "locked", "x");
    HANDLE lock = CreateFileW((dir / "locked").c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    CHECK(lock != INVALID_HANDLE_VALUE);
    CHECK(recycle_file(utf8(dir / "locked")).status == RecycleStatus::failed);
    CloseHandle(lock);
    CHECK(fs::exists(dir / "locked"));
    CHECK(recycle_file(utf8(dir / "missing")).status != RecycleStatus::recycled);
    CHECK(recycle_file("").status != RecycleStatus::recycled);
}

// 150 numbered files in three folders, taking turns.
static std::vector<std::string> make_many(const fs::path &dir)
{
    std::vector<std::string> paths;
    for (int i = 0; i < 150; ++i) {
        const fs::path file = make_folder(dir, ("folder " + std::to_string(i % 3)).c_str()) / std::to_string(i);
        write(file, "content of " + std::to_string(i));
        paths.push_back(utf8(file));
    }
    return paths;
}

static bool there(const std::string &path) { return fs::exists(from_utf8(path)); }

// Many at once, with some that fail or are not to be touched in between. Each is
// asked about right before it goes, when all before it are done with.
static void test_many_at_once(const fs::path &base)
{
    const std::vector<std::string> paths = make_many(base / "many");
    const auto skipped = [](std::size_t i) { return i % 40 == 7 || i == 64 || i == 149; };
    const auto locked = [](std::size_t i) { return i % 50 == 20 || i == 21 || i == 63; };
    std::vector<HANDLE> locks;
    for (std::size_t i = 0; i < paths.size(); ++i)
        if (locked(i))
            locks.push_back(CreateFileW(from_utf8(paths[i]).c_str(), GENERIC_READ, 0, nullptr, OPEN_EXISTING, 0, nullptr));

    std::vector<RecycleResult> results(paths.size());
    std::vector<int> asked(paths.size()), told(paths.size());
    std::size_t next = 0;
    recycle_files(
        paths,
        [&](std::size_t i) {
            CHECK(i == next++ && there(paths[i]) && ++asked[i] == 1);
            if (i > 0) CHECK(there(paths[i - 1]) == (skipped(i - 1) || locked(i - 1)));
            if (i > 0) CHECK(told[i - 1] == !skipped(i - 1));
            return skipped(i) ? Go::skip : Go::ahead;
        },
        [&](std::size_t i, RecycleResult r) {
            ++told[i];
            results[i] = std::move(r);
        });
    for (HANDLE h : locks) CloseHandle(h);

    for (std::size_t i = 0; i < paths.size(); ++i) {
        const bool stays = skipped(i) || locked(i);
        CHECK(asked[i] == 1 && told[i] == !skipped(i) && there(paths[i]) == stays);
        CHECK(results[i].status == (stays ? RecycleStatus::failed : RecycleStatus::recycled));
        if (stays) CHECK(read(from_utf8(paths[i])) == "content of " + std::to_string(i));
        if (results[i].status != RecycleStatus::recycled) continue;
        CHECK(read(from_utf8(results[i].bin_path)) == "content of " + std::to_string(i));
        remove_from_bin(results[i].bin_path);
    }
}

// Stopping, and errors in the callbacks, take effect before the next file.
static void test_ending_early(const fs::path &base)
{
    for (const char *how : {"stop", "throw before", "throw after"}) {
        const std::string_view what = how;
        const std::vector<std::string> paths = make_many(base / how);
        std::vector<std::string> in_bin;
        bool thrown = false;
        try {
            recycle_files(
                paths,
                [&](std::size_t i) {
                    if (i == 10 && what == "throw before") throw std::bad_alloc();
                    return i == 10 && what == "stop" ? Go::stop : Go::ahead;
                },
                [&](std::size_t i, const RecycleResult &r) {
                    CHECK(r.status == RecycleStatus::recycled);
                    in_bin.push_back(r.bin_path);
                    if (i == 9 && what == "throw after") throw std::bad_alloc();
                });
        } catch (const std::bad_alloc &) {
            thrown = true;
        }
        CHECK(thrown == (what != "stop") && in_bin.size() == 10);
        for (std::size_t i = 0; i < paths.size(); ++i) CHECK(there(paths[i]) == (i >= 10));
        for (const std::string &path : in_bin) remove_from_bin(path);
    }
}

// Files that Windows could only delete for good have to stay.
static void test_never_for_good(const fs::path &base)
{
    const fs::path dir = make_folder(base, "refuse");

    // Far larger than any bin's limit, though it takes no space.
    const fs::path huge = dir / "huge";
    HANDLE h = CreateFileW(huge.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, 0, nullptr);
    DWORD n = 0;
    LARGE_INTEGER end;
    end.QuadPart = 8LL << 40;
    CHECK(DeviceIoControl(h, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &n, nullptr) &&
          SetFilePointerEx(h, end, nullptr, FILE_BEGIN) && SetEndOfFile(h));
    CloseHandle(h);
    // Ask first: recycling it without that check would put a question from
    // Windows on the screen of whoever runs this.
    const bool fits = fits_in_recycle_bin(utf8(huge));
    CHECK(!fits);
    if (!fits) CHECK(recycle_file(utf8(huge)).status == RecycleStatus::not_recyclable);
    CHECK(fs::exists(huge));
    write(dir / "small", "x");
    CHECK(fits_in_recycle_bin(utf8(dir / "small")));
    CHECK(!fits_in_recycle_bin(utf8(dir / "missing")));

    // Paths too long for the shell.
    fs::path deep = L"\\\\?\\" + dir.wstring();
    for (int i = 0; i < 3; ++i) deep /= std::wstring(100, L'd');
    fs::create_directories(deep);
    write(deep / "file", "x");
    const std::string plain = utf8(deep / "file").substr(4);
    CHECK(recycle_file(plain).status == RecycleStatus::not_recyclable);
    CHECK(fs::exists(deep / "file"));
    // One by one: libstdc++'s remove_all() never returns for paths this long.
    CHECK(DeleteFileW((deep / "file").c_str()));
    for (; deep.filename() != "refuse"; deep = deep.parent_path()) CHECK(RemoveDirectoryW(deep.c_str()));

    // The same where only the file's own path is too long, not its folder's.
    fs::path folder = dir;
    while (folder.wstring().size() < 190) folder /= std::wstring(40, L'd');
    fs::create_directories(folder);
    const fs::path file = folder / std::wstring(100, L'f');
    write(L"\\\\?\\" + file.wstring(), "x");
    CHECK(recycle_file(utf8(file)).status == RecycleStatus::not_recyclable);
    CHECK(DeleteFileW((L"\\\\?\\" + file.wstring()).c_str())); // so it was still there

    // The shell would take "name." for "name", which is another file.
    const fs::path dotted = L"\\\\?\\" + (dir / "name.").wstring();
    write(dir / "name", "innocent");
    write(dotted, "x");
    CHECK(recycle_file(utf8(dir / "name.")).status == RecycleStatus::not_recyclable);
    CHECK(read(dir / "name") == "innocent" && fs::exists(dotted));
    fs::remove(dotted);
}

static void test_protected_folders(const fs::path &base)
{
    wchar_t buffer[MAX_PATH];
    const UINT length = GetWindowsDirectoryW(buffer, MAX_PATH);
    const fs::path windows(std::wstring(buffer, length));
    const std::string w = utf8(windows);
    std::string upper = w;
    for (char &c : upper) c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));

    for (const std::string &p : {w, w + "\\x", upper + "\\X", "\\\\?\\" + w + "\\x"})
        CHECK(is_protected_path(p) && is_protected_file(p));
    for (const char *variable : {"ProgramFiles", "ProgramFiles(x86)"})
        if (const char *folder = std::getenv(variable)) CHECK(is_protected_path(folder + std::string("\\a\\b")));
    for (const std::string &p : {w + "2\\x", w.substr(0, 3) + "x", utf8(base / "x"), std::string()})
        CHECK(!is_protected_path(p) && !is_protected_file(p));

    // Refused before anything else. There is no such file, just in case.
    CHECK(recycle_file(w + "\\dupes-test-no-such-file").status == RecycleStatus::protected_file);

    // Seen through a junction as well.
    const fs::path junction = base / "junction";
    const std::wstring command = L"mklink /J \"" + junction.wstring() + L"\" \"" + windows.wstring() + L"\" >nul";
    CHECK(_wsystem(command.c_str()) == 0);
    const std::string inside = utf8(junction / "win.ini");
    CHECK(fs::exists(junction / "win.ini"));
    CHECK(!is_protected_path(inside) && is_protected_file(inside));
    CHECK(RemoveDirectoryW(junction.c_str())); // the junction only; fails on a real folder with files
}

// Scan, select, recycle and take the outcome in, all of it for real.
static void test_everything(const fs::path &base)
{
    const fs::path dir = make_folder(base, "everything");
    for (const char *f : {"a", "b", "c"}) write(dir / f, "same content");
    CHECK(CreateHardLinkW((dir / "a2").c_str(), (dir / "a").c_str(), nullptr));
    fs::last_write_time(dir / "c", fs::last_write_time(dir / "c") + 1h);
    write(dir / "alone", "different");

    Results results;
    results.append(scan(dir));
    results.select_all_but(Keep::newest);
    CHECK(results.selected_files() == 3 && results.selected_bytes() == 24);

    std::vector<std::string> in_bin;
    RecycleSession session(results.jobs(), [&](std::span<const std::string> paths, const BeforeRecycling &before,
                                               const AfterRecycling &after) {
        recycle_files(paths, before, [&](std::size_t i, const RecycleResult &r) {
            if (r.status == RecycleStatus::recycled) in_bin.push_back(r.bin_path);
            after(i, r);
        });
    });
    const Run result = finish(session);
    CHECK(result.end == RecycleEnd::completed && in_bin.size() == 3);
    CHECK(results.apply(result.reports) == 24 && results.groups().empty());
    CHECK(read(dir / "c") == "same content" && read(dir / "alone") == "different");
    CHECK(std::distance(fs::directory_iterator(dir), {}) == 2);
    for (const std::string &path : in_bin) remove_from_bin(path);
}

int main()
{
    const fs::path base =
        fs::canonical(fs::temp_directory_path()) / ("dupes-recycle-" + std::to_string(GetCurrentProcessId()));
    fs::create_directories(base);

    test_selection();
    test_protected_selection();
    test_apply();
    test_random_selections();
    test_rechecks(base);
    test_stopping(base);
    test_real_bin(base);
    test_many_at_once(base);
    test_ending_early(base);
    test_never_for_good(base);
    test_protected_folders(base);
    test_everything(base);

    std::error_code error;
    fs::remove_all(base, error);
    CHECK(!error && !fs::exists(base));
    if (g_failures == 0) std::puts("all recycle tests passed");
    return g_failures != 0;
}
