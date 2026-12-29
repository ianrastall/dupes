#include "scan_view_model.hpp"

#include "reveal.hpp"
#include "text.hpp"

#include <QDir>

#include <algorithm>
#include <chrono>
#include <system_error>
#include <utility>

using namespace std::chrono_literals;

namespace dupes {

ScanViewModel::ScanViewModel(QObject *parent)
    : ScanViewModel(revealInExplorer, recycle_files, parent)
{
}

ScanViewModel::ScanViewModel(Reveal reveal, RecycleSession::Recycler recycler, QObject *parent)
    : QObject(parent), reveal_(std::move(reveal)), recycler_(std::move(recycler))
{
    connect(&results_, &DuplicatesModel::selectionChanged, this, &ScanViewModel::selectionChanged);
    timer_.setInterval(50ms);
    connect(&timer_, &QTimer::timeout, this, &ScanViewModel::poll);
}

void ScanViewModel::setFolder(const QString &folder)
{
    if (folder == folder_) return;
    const bool could_start = canStart();
    folder_ = folder;
    Q_EMIT folderChanged();
    if (canStart() != could_start) Q_EMIT canStartChanged();
}

void ScanViewModel::setFolderUrl(const QUrl &url)
{
    if (url.isLocalFile()) setFolder(QDir::toNativeSeparators(url.toLocalFile()));
}

void ScanViewModel::setMinSize(qint64 bytes)
{
    bytes = std::max<qint64>(bytes, 1);
    if (bytes == min_size_) return;
    min_size_ = bytes;
    Q_EMIT minSizeChanged();
}

void ScanViewModel::start()
{
    if (!canStart()) return;
    results_.clear();
    setNotice({});
    error_.clear();
    recycled_text_.clear();
    progress_ = {};
    summary_ = {};
    scanned_min_size_ = min_size_;
    try {
        session_ = std::make_unique<ScanSession>(ScanRequest{
            folder_.trimmed().toStdString(), static_cast<std::uint64_t>(min_size_)});
        state_ = State::Scanning;
        timer_.start();
    } catch (const std::system_error &) {
        state_ = State::Failed;
        error_ = tr("Windows couldn't start the scan. Try again.");
    }
    stateChanged();
}

void ScanViewModel::stateChanged()
{
    Q_EMIT statusChanged();
    Q_EMIT canStartChanged();
    Q_EMIT selectionChanged(); // whether anything can be selected or recycled
}

void ScanViewModel::cancel()
{
    if (!busy() || cancelling_) return;
    if (session_) session_->cancel();
    if (recycling_) recycling_->cancel();
    cancelling_ = true;
    Q_EMIT statusChanged();
}

void ScanViewModel::poll()
{
    if (session_) pollScan();
    else pollRecycling();
}

void ScanViewModel::pollScan()
{
    Update update = session_->poll();
    results_.append(std::move(update.groups));
    if (update.progress) progress_ = *update.progress;
    if (update.finished) {
        finish(*update.finished);
        stateChanged();
    } else if (update.progress) {
        Q_EMIT statusChanged();
    }
}

void ScanViewModel::finish(const ScanResult &result)
{
    timer_.stop();
    session_.reset();
    cancelling_ = false;
    if (result) {
        summary_ = result->summary;
        state_ = result->cancelled ? State::Cancelled : State::Finished;
        return;
    }
    state_ = State::Failed;
    switch (result.error()) {
    case ScanError::invalid_argument:
    case ScanError::unreadable_root:
        error_ = tr("Can't read that folder. Check that it exists and that you have access.");
        break;
    case ScanError::out_of_memory:
        error_ = tr("Ran out of memory. Try a smaller folder or a larger minimum size.");
        break;
    }
}

void ScanViewModel::toggleSelected(int row)
{
    if (!busy()) results_.toggle(row);
}

void ScanViewModel::selectAllButNewest()
{
    if (!busy()) results_.selectAllBut(Keep::newest);
}

void ScanViewModel::selectAllButOldest()
{
    if (!busy()) results_.selectAllBut(Keep::oldest);
}

void ScanViewModel::clearSelection()
{
    if (!busy()) results_.clearSelection();
}

QString ScanViewModel::selectionText() const
{
    const Results &r = results_.results();
    if (r.selected_files() == 0) return tr("Nothing selected");
    return tr("Selected files: %1, using %2")
        .arg(numberText(r.selected_files()), sizeText(r.selected_bytes()));
}

void ScanViewModel::recycle()
{
    if (!canRecycle()) return;
    setNotice({});
    reports_.clear();
    to_recycle_ = results_.results().selected_files();
    try {
        recycling_ = std::make_unique<RecycleSession>(results_.results().jobs(), recycler_);
        state_before_recycling_ = std::exchange(state_, State::Recycling);
        timer_.start();
    } catch (const std::system_error &) {
        setNotice(tr("Windows couldn't start moving the files. Nothing was changed. Try again."));
    }
    stateChanged();
}

void ScanViewModel::pollRecycling()
{
    const RecycleUpdate update = recycling_->poll();
    reports_.insert(reports_.end(), update.reports.begin(), update.reports.end());
    if (update.finished) {
        finishRecycling(*update.finished);
        stateChanged();
    } else if (!update.reports.empty()) {
        Q_EMIT statusChanged();
    }
}

void ScanViewModel::finishRecycling(RecycleEnd end)
{
    timer_.stop();
    recycling_.reset();
    cancelling_ = false;
    state_ = state_before_recycling_;

    std::uint64_t recycled = 0, changed = 0, protected_files = 0, not_moved = 0;
    for (const RecycleReport &r : reports_) {
        switch (r.status) {
        case RecycleStatus::recycled: ++recycled; break;
        case RecycleStatus::changed:
        case RecycleStatus::no_copy_left: ++changed; break;
        case RecycleStatus::protected_file: ++protected_files; break;
        case RecycleStatus::not_recyclable:
        case RecycleStatus::failed: ++not_moved; break;
        }
    }
    const std::uint64_t freed = results_.apply(reports_);

    std::uint64_t reclaimable = 0;
    for (const Group &group : results_.results().groups()) reclaimable += group.reclaimable;
    recycled_text_ = end == RecycleEnd::cancelled ? tr("Stopped. ") : QString();
    recycled_text_ += tr("Files moved to the Recycle Bin: %1 of %2.")
                          .arg(numberText(recycled), numberText(to_recycle_));
    if (freed) recycled_text_ += tr(" Emptying it frees %1.").arg(sizeText(freed));
    recycled_text_ += tr(" Duplicate groups left: %1. Reclaimable: %2.")
                          .arg(numberText(results_.results().groups().size()), sizeText(reclaimable));

    QStringList notes;
    if (changed)
        notes << tr("Left alone, because the file or its last copy changed since the scan: %1.")
                     .arg(numberText(changed));
    if (protected_files)
        notes << tr("Left alone, because they belong to Windows or a program: %1.")
                     .arg(numberText(protected_files));
    if (not_moved)
        notes << tr("Couldn't be moved, because they are in use or don't fit in the Recycle Bin: %1.")
                     .arg(numberText(not_moved));
    if (end == RecycleEnd::out_of_memory) notes << tr("Ran out of memory before the end.");
    setNotice(notes.join(QLatin1Char(' ')));
}

bool ScanViewModel::progressKnown() const
{
    return state_ == State::Recycling ||
           (state_ == State::Scanning && progress_.stage != DUPE_STAGE_WALK);
}

double ScanViewModel::progress() const
{
    if (!progressKnown()) return 0;
    if (state_ == State::Recycling)
        return static_cast<double>(reports_.size()) / static_cast<double>(to_recycle_);
    // Opening files is most of the work when sampling, reading them when hashing.
    const bool sampling = progress_.stage == DUPE_STAGE_SAMPLE;
    const auto done = sampling ? progress_.files_done : progress_.bytes_done;
    const auto total = sampling ? progress_.files_total : progress_.bytes_total;
    return total == 0 ? 1 : static_cast<double>(done) / static_cast<double>(total);
}

QString ScanViewModel::statusText() const
{
    switch (state_) {
    case State::Idle:
        return tr("Choose a folder to scan. Scanning never changes your files.");
    case State::Failed: return error_;
    case State::Recycling:
        return cancelling_ ? tr("Stopping...")
                           : tr("Moving to the Recycle Bin, %1 of %2")
                                 .arg(numberText(reports_.size()), numberText(to_recycle_));
    case State::Finished: return outcomeText();
    case State::Cancelled: return tr("Stopped early, so these results are incomplete. ") + outcomeText();
    case State::Scanning: break;
    }
    if (cancelling_) return tr("Stopping...");
    switch (progress_.stage) {
    case DUPE_STAGE_WALK:
        return tr("Step 1 of 3: listing files, %1 so far").arg(numberText(progress_.files_done));
    case DUPE_STAGE_SAMPLE:
        return tr("Step 2 of 3: comparing parts of files, %1 of %2")
            .arg(numberText(progress_.files_done), numberText(progress_.files_total));
    case DUPE_STAGE_HASH:
        return tr("Step 3 of 3: comparing whole files, %1 of %2")
            .arg(sizeText(progress_.bytes_done), sizeText(progress_.bytes_total));
    }
    return {};
}

QString ScanViewModel::outcomeText() const
{
    if (!recycled_text_.isEmpty()) return recycled_text_;
    QString text;
    if (summary_.groups) {
        text = tr("Duplicate groups: %1. Reclaimable: %2. Files listed: %3.")
                   .arg(numberText(summary_.groups), sizeText(summary_.reclaimable),
                        numberText(summary_.files));
    } else {
        text = scanned_min_size_ > 1 ? tr("No duplicates of %1 or larger found.")
                                           .arg(sizeText(static_cast<std::uint64_t>(scanned_min_size_)))
                                     : tr("No duplicates found.");
        text += tr(" Files listed: %1.").arg(numberText(summary_.files));
    }
    if (summary_.issues) text += tr(" Couldn't read: %1.").arg(numberText(summary_.issues));
    if (summary_.skipped_cloud)
        text += tr(" Online-only, not checked: %1.").arg(numberText(summary_.skipped_cloud));
    return text;
}

void ScanViewModel::reveal(int row)
{
    const std::optional<QString> path = results_.pathAt(row);
    if (!path) return;
    setNotice(reveal_(*path) ? QString()
                             : tr("Couldn't open the location of %1. It may have been moved.")
                                   .arg(*path));
}

void ScanViewModel::setNotice(const QString &notice)
{
    if (notice == notice_) return;
    notice_ = notice;
    Q_EMIT noticeChanged();
}

} // namespace dupes
