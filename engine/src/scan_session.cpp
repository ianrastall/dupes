#include "dupes/scan_session.hpp"

#include <algorithm>
#include <exception>
#include <span>
#include <utility>

namespace dupes {

namespace {

Group copy(const dupe_group &from)
{
    Group to;
    to.size = from.size;
    std::ranges::copy(from.digest, to.digest.begin());
    to.physical_count = from.physical_count;
    to.reclaimable = from.reclaimable;
    to.files.reserve(from.file_count);
    for (const dupe_file &f : std::span(from.files, from.file_count)) {
        File &file = to.files.emplace_back(f.path, f.mtime, std::nullopt, f.physical);
        if (f.has_id) {
            FileId &id = file.id.emplace();
            id.volume = f.volume;
            std::ranges::copy(f.file_id, id.id.begin());
        }
    }
    return to;
}

} // namespace

// The functions handed to the core. An exception must not unwind through C
// code, so a failed allocation is noted here and stops the scan instead.
struct ScanSession::Callbacks {
    ScanSession &session;
    std::stop_token stop;
    bool out_of_memory = false;

    template <typename Work>
    static void guarded(void *user, Work work) noexcept
    {
        auto &self = *static_cast<Callbacks *>(user);
        if (self.out_of_memory) return;
        try {
            work(self.session);
        } catch (const std::exception &) {
            self.out_of_memory = true;
        }
    }

    static void on_progress(void *user, const dupe_progress *p) noexcept
    {
        guarded(user, [p](ScanSession &s) {
            std::scoped_lock lock(s.mutex_);
            s.pending_.progress = *p;
        });
    }

    static void on_group(void *user, const dupe_group *g) noexcept
    {
        guarded(user, [g](ScanSession &s) {
            Group group = copy(*g);
            std::scoped_lock lock(s.mutex_);
            s.pending_.groups.push_back(std::move(group));
        });
    }

    static void on_issue(void *user, const dupe_issue *i) noexcept
    {
        guarded(user, [i](ScanSession &s) {
            Issue issue{i->kind, i->path, i->os_error};
            std::scoped_lock lock(s.mutex_);
            s.pending_.issues.push_back(std::move(issue));
        });
    }

    static bool should_cancel(void *user) noexcept
    {
        const auto &self = *static_cast<const Callbacks *>(user);
        return self.out_of_memory || self.stop.stop_requested();
    }
};

ScanSession::ScanSession(ScanRequest request)
    : request_(std::move(request)), thread_([this](std::stop_token stop) { run(std::move(stop)); })
{
}

Update ScanSession::poll()
{
    std::scoped_lock lock(mutex_);
    return std::exchange(pending_, {});
}

void ScanSession::run(std::stop_token stop) noexcept
{
    ScanResult result = std::unexpected(ScanError::invalid_argument);

    // The core would stop reading at an embedded null and scan another folder.
    if (!request_.root.contains('\0')) {
        Callbacks self{*this, std::move(stop)};
        const dupe_options options{.min_size = request_.min_size};
        const dupe_callbacks callbacks{.user = &self,
                                       .on_progress = Callbacks::on_progress,
                                       .on_group = Callbacks::on_group,
                                       .on_issue = Callbacks::on_issue,
                                       .should_cancel = Callbacks::should_cancel};
        Summary summary{};
        const dupe_status status =
            dupe_scan(request_.root.c_str(), &options, &callbacks, &summary);

        if (self.out_of_memory) {
            result = std::unexpected(ScanError::out_of_memory);
        } else {
            switch (status) {
            case DUPE_OK: result = ScanOutcome{summary, false}; break;
            case DUPE_CANCELLED: result = ScanOutcome{summary, true}; break;
            case DUPE_ERR_ARGUMENT: result = std::unexpected(ScanError::invalid_argument); break;
            case DUPE_ERR_ROOT: result = std::unexpected(ScanError::unreadable_root); break;
            case DUPE_ERR_MEMORY: result = std::unexpected(ScanError::out_of_memory); break;
            }
        }
    }

    std::scoped_lock lock(mutex_);
    pending_.finished = result;
}

} // namespace dupes
