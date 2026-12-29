#include "dupes/recycle_session.hpp"

#include <algorithm>
#include <exception>
#include <utility>

namespace dupes {

namespace {

bool unchanged(const File &file, std::uint64_t size)
{
    dupe_file f{};
    f.path = file.path.c_str();
    f.mtime = file.mtime;
    f.has_id = file.id.has_value();
    if (file.id) {
        f.volume = file.id->volume;
        std::ranges::copy(file.id->id, f.file_id);
    }
    return dupe_check(&f, size) == DUPE_CHECK_SAME;
}

} // namespace

RecycleSession::RecycleSession(std::vector<RecycleJob> jobs, Recycler recycler)
    : jobs_(std::move(jobs)), recycler_(std::move(recycler))
{
    // Room for every report up front: once a file has been recycled, saying so
    // must not fail for lack of memory.
    std::size_t total = 0;
    for (const RecycleJob &job : jobs_) total += job.targets.size();
    reports_.reserve(total);
    thread_ = std::jthread([this](const std::stop_token &stop) { run(stop); });
}

RecycleUpdate RecycleSession::poll()
{
    std::scoped_lock lock(mutex_);
    RecycleUpdate update;
    update.reports.assign(reports_.begin() + static_cast<std::ptrdiff_t>(delivered_),
                          reports_.end());
    delivered_ = reports_.size();
    update.finished = std::exchange(end_, std::nullopt);
    return update;
}

void RecycleSession::run(const std::stop_token &stop) noexcept
{
    RecycleEnd end = RecycleEnd::out_of_memory;
    try {
        end = process(stop);
    } catch (const std::exception &) {
        // What was done so far has been reported.
    }
    std::scoped_lock lock(mutex_);
    end_ = end;
}

RecycleEnd RecycleSession::process(const std::stop_token &stop)
{
    struct Item {
        const RecycleJob *job;
        const RecycleJob::Target *target;
    };
    std::vector<Item> items;
    std::vector<std::string> paths;
    for (const RecycleJob &job : jobs_) {
        for (const RecycleJob::Target &target : job.targets) {
            items.push_back({&job, &target});
            paths.push_back(target.info.path);
        }
    }

    const auto report = [&](std::size_t i, RecycleStatus status) {
        std::scoped_lock lock(mutex_);
        reports_.push_back({items[i].job->group, items[i].target->file, status});
    };
    RecycleEnd end = RecycleEnd::completed;
    recycler_(
        paths,
        [&](std::size_t i) {
            if (stop.stop_requested()) {
                end = RecycleEnd::cancelled;
                return Go::stop;
            }
            const auto reason = objection(*items[i].job, items[i].target->info);
            if (!reason) return Go::ahead;
            report(i, *reason);
            return Go::skip;
        },
        [&](std::size_t i, const RecycleResult &result) { report(i, result.status); });
    return end;
}

// Why the file must not be recycled now, if so.
std::optional<RecycleStatus> RecycleSession::objection(const RecycleJob &job, const File &file)
{
    const auto still_there = [&](const File &kept) {
        return kept.path != file.path && unchanged(kept, job.size);
    };
    if (!std::ranges::any_of(job.keep, still_there)) return RecycleStatus::no_copy_left;
    if (!unchanged(file, job.size)) return RecycleStatus::changed;
    return std::nullopt;
}

} // namespace dupes
