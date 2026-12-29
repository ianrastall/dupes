#pragma once

#include "duplicates_model.hpp"
#include "dupes/recycle_session.hpp"
#include "dupes/scan_session.hpp"

#include <QObject>
#include <QString>
#include <QTimer>
#include <QUrl>

#include <functional>
#include <memory>
#include <vector>

namespace dupes {

// Everything the main window shows and does. The view only binds to this.
class ScanViewModel : public QObject {
    Q_OBJECT
    Q_PROPERTY(QString folder READ folder WRITE setFolder NOTIFY folderChanged)
    Q_PROPERTY(qint64 minSize READ minSize WRITE setMinSize NOTIFY minSizeChanged)
    Q_PROPERTY(State state READ state NOTIFY statusChanged)
    Q_PROPERTY(bool busy READ busy NOTIFY statusChanged)
    Q_PROPERTY(bool cancelling READ cancelling NOTIFY statusChanged)
    Q_PROPERTY(bool canStart READ canStart NOTIFY canStartChanged)
    Q_PROPERTY(bool progressKnown READ progressKnown NOTIFY statusChanged)
    Q_PROPERTY(double progress READ progress NOTIFY statusChanged)
    Q_PROPERTY(QString statusText READ statusText NOTIFY statusChanged)
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    Q_PROPERTY(bool canSelect READ canSelect NOTIFY selectionChanged)
    Q_PROPERTY(bool canRecycle READ canRecycle NOTIFY selectionChanged)
    Q_PROPERTY(QString selectionText READ selectionText NOTIFY selectionChanged)
    Q_PROPERTY(dupes::DuplicatesModel *results READ results CONSTANT)

public:
    // Recycling returns to the state of the scan it started from.
    enum class State { Idle, Scanning, Finished, Cancelled, Failed, Recycling };
    Q_ENUM(State)

    using Reveal = std::function<bool(const QString &path)>;

    explicit ScanViewModel(QObject *parent = nullptr);
    explicit ScanViewModel(Reveal reveal, RecycleSession::Recycler recycler = recycle_files,
                           QObject *parent = nullptr);

    QString folder() const { return folder_; }
    void setFolder(const QString &folder);
    qint64 minSize() const { return min_size_; }
    void setMinSize(qint64 bytes);

    State state() const { return state_; }
    bool busy() const { return state_ == State::Scanning || state_ == State::Recycling; }
    bool cancelling() const { return cancelling_; }
    bool canStart() const { return !busy() && !folder_.trimmed().isEmpty(); }
    // Progress runs from 0 to 1 once in each stage whose size is known.
    bool progressKnown() const;
    double progress() const;
    QString statusText() const;
    QString notice() const { return notice_; } // last failed action, or empty
    bool canSelect() const { return !busy() && results_.count() > 0; }
    bool canRecycle() const { return !busy() && results_.results().selected_files() > 0; }
    QString selectionText() const;
    DuplicatesModel *results() { return &results_; }

    Q_INVOKABLE void setFolderUrl(const QUrl &url); // as given by a folder dialog
    Q_INVOKABLE void start();
    Q_INVOKABLE void cancel();
    Q_INVOKABLE void reveal(int row); // does nothing for a header row

    // The selection cannot change while busy.
    Q_INVOKABLE void toggleSelected(int row);
    Q_INVOKABLE void selectAllButNewest();
    Q_INVOKABLE void selectAllButOldest();
    Q_INVOKABLE void clearSelection();
    // Moves the selected files to the Recycle Bin. The view confirms it first.
    Q_INVOKABLE void recycle();

Q_SIGNALS:
    void folderChanged();
    void minSizeChanged();
    void statusChanged();
    void canStartChanged();
    void noticeChanged();
    void selectionChanged();

private:
    void poll();
    void pollScan();
    void pollRecycling();
    void finish(const ScanResult &result);
    void finishRecycling(RecycleEnd end);
    void stateChanged();
    void setNotice(const QString &notice);
    QString outcomeText() const;

    Reveal reveal_;
    RecycleSession::Recycler recycler_;
    QString folder_;
    qint64 min_size_ = 1024 * 1024;

    State state_ = State::Idle;
    bool cancelling_ = false;
    Progress progress_{};
    Summary summary_{};
    qint64 scanned_min_size_ = 0; // min_size_ when the last scan started
    QString error_;
    QString notice_;

    DuplicatesModel results_;
    QTimer timer_;
    std::unique_ptr<ScanSession> session_; // set while scanning

    State state_before_recycling_ = State::Idle;
    std::uint64_t to_recycle_ = 0;
    std::vector<RecycleReport> reports_;
    QString recycled_text_; // outcome of recycling, or empty since the last scan
    std::unique_ptr<RecycleSession> recycling_; // set while recycling
};

} // namespace dupes
