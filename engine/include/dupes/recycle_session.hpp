// Moves chosen files to the Recycle Bin, on its own thread.
#pragma once

#include "dupes/scan_session.hpp"

#include <cstddef>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

namespace dupes {

// ---- the Recycle Bin itself ----

enum class RecycleStatus {
    recycled,
    changed,        // not touched: the file is not as it was scanned
    no_copy_left,   // not touched: no unchanged copy to keep was found
    protected_file, // not touched: it belongs to Windows or an installed program
    not_recyclable, // not touched: it could only be deleted for good
    failed,         // Windows reported an error
};

struct RecycleResult {
    RecycleStatus status = RecycleStatus::failed;
    std::string bin_path; // where the file is now, if recycled
};

// Asked right before each file is moved. Skipped files are not reported.
enum class Go { ahead, skip, stop };
using BeforeRecycling = std::function<Go(std::size_t index)>;
using AfterRecycling = std::function<void(std::size_t index, RecycleResult result)>;

// Moves files to the Recycle Bin, one after the other but many per request to
// Windows, which is several times faster. Never deletes a file for good. Calls
// back on this thread, and passes on what the callbacks throw.
void recycle_files(std::span<const std::string> paths, const BeforeRecycling &before,
                   const AfterRecycling &after);

// The same for a single file.
RecycleResult recycle_file(const std::string &path) noexcept;

// Whether the file fits in its drive's Recycle Bin beside what is there already.
// If it did not, Windows would offer to delete it for good, or make room by
// deleting older files for good. Unknown counts as no. recycle_files() checks it.
bool fits_in_recycle_bin(const std::string &path);

// True inside the Windows and Program Files folders. The first looks only at
// the path; the second also sees through links and substituted drives.
bool is_protected_path(std::string_view path);
bool is_protected_file(const std::string &path);

// ---- a run over many files ----

// The files to recycle from one group, and those that must stay.
struct RecycleJob {
    struct Target {
        std::size_t file = 0; // index within the group
        File info;
    };
    std::size_t group = 0; // index of the group
    std::uint64_t size = 0;
    std::vector<File> keep;
    std::vector<Target> targets;
};

struct RecycleReport {
    std::size_t group = 0;
    std::size_t file = 0;
    RecycleStatus status{};
};

enum class RecycleEnd { completed, cancelled, out_of_memory };

struct RecycleUpdate {
    std::vector<RecycleReport> reports; // new since the previous poll()
    std::optional<RecycleEnd> finished; // set once, in the last update
};

// Right before each file is recycled, the file and a copy that stays are
// checked against the scan. A file that cannot be recycled is skipped.
class RecycleSession {
public:
    // Does what recycle_files() does, or stands in for it.
    using Recycler = std::function<void(std::span<const std::string> paths,
                                        const BeforeRecycling &before, const AfterRecycling &after)>;

    // Throws std::system_error if the thread cannot be started.
    explicit RecycleSession(std::vector<RecycleJob> jobs, Recycler recycler = recycle_files);

    // Stops after the file in hand, and waits for that.
    ~RecycleSession() = default;

    RecycleSession(const RecycleSession &) = delete;
    RecycleSession &operator=(const RecycleSession &) = delete;

    void cancel() noexcept { thread_.request_stop(); }
    [[nodiscard]] RecycleUpdate poll();

private:
    void run(const std::stop_token &stop) noexcept;
    RecycleEnd process(const std::stop_token &stop);
    static std::optional<RecycleStatus> objection(const RecycleJob &job, const File &file);

    const std::vector<RecycleJob> jobs_;
    const Recycler recycler_;
    std::mutex mutex_;
    std::vector<RecycleReport> reports_; // guarded by mutex_; never reallocates
    std::size_t delivered_ = 0;          // guarded by mutex_
    std::optional<RecycleEnd> end_;      // guarded by mutex_
    std::jthread thread_;                // last, so it stops first
};

} // namespace dupes
