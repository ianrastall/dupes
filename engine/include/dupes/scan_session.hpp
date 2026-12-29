// C++ face of the C core: one scan, running on its own thread.
#pragma once

#include "dupe/dupe.h"

#include <array>
#include <cstdint>
#include <expected>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

namespace dupes {

// All paths are UTF-8.

struct FileId {
    std::uint64_t volume = 0;
    std::array<std::uint8_t, 16> id{};
    bool operator==(const FileId &) const = default;
};

struct File {
    std::string path;
    std::int64_t mtime = 0;     // FILETIME ticks, see dupe_file
    std::optional<FileId> id;   // empty if the file system gave none
    std::uint32_t physical = 0; // equal values within a group are hard links
};

struct Group {
    std::uint64_t size = 0;
    std::array<std::uint8_t, 32> digest{};
    std::vector<File> files;
    std::uint32_t physical_count = 0;
    std::uint64_t reclaimable = 0;
};

struct Issue {
    dupe_issue_kind kind{};
    std::string path;
    std::uint32_t os_error = 0;
};

using Progress = dupe_progress;
using Summary = dupe_summary;

enum class ScanError { invalid_argument, unreadable_root, out_of_memory };

// Cancelling is not an error: the groups found so far are still correct.
struct ScanOutcome {
    Summary summary{};
    bool cancelled = false;
};
using ScanResult = std::expected<ScanOutcome, ScanError>;

struct ScanRequest {
    std::string root;
    std::uint64_t min_size = 1;
};

// Everything that happened since the previous poll().
struct Update {
    std::optional<Progress> progress; // only the latest
    std::vector<Group> groups;
    std::vector<Issue> issues;
    std::optional<ScanResult> finished; // set once, in the last update
};

// Starts scanning when constructed. Rather than calling back from its thread,
// it collects results until the owner asks, so a UI can poll on a timer.
class ScanSession {
public:
    // Throws std::system_error if the thread cannot be started.
    explicit ScanSession(ScanRequest request);

    // Cancels the scan if it is still running, and waits for it to stop.
    ~ScanSession() = default;

    ScanSession(const ScanSession &) = delete;
    ScanSession &operator=(const ScanSession &) = delete;

    // Returns at once; the scan has stopped when poll() reports finished.
    void cancel() noexcept { thread_.request_stop(); }

    [[nodiscard]] Update poll();

private:
    struct Callbacks;
    void run(std::stop_token stop) noexcept;

    const ScanRequest request_;
    std::mutex mutex_;
    Update pending_;      // guarded by mutex_
    std::jthread thread_; // last, so it stops before the rest is destroyed
};

} // namespace dupes
