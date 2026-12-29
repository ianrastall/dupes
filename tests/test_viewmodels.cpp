// Tests the view models with real scans, but without any window.
#include "one_by_one.hpp"
#include "scan_view_model.hpp"

#include <QAbstractItemModelTester>
#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QLocale>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <atomic>
#include <cstdio>

using dupes::DuplicatesModel;
using dupes::ScanViewModel;
using State = ScanViewModel::State;

namespace {

std::int64_t fileTime(const QDateTime &time)
{
    return (time.toMSecsSinceEpoch() + 11'644'473'600'000) * 10'000;
}

dupes::Group makeGroup(int number, int files)
{
    dupes::Group g;
    g.size = 2048;
    g.physical_count = static_cast<std::uint32_t>(files);
    g.reclaimable = g.size * (g.physical_count - 1);
    for (int i = 0; i < files; ++i)
        g.files.emplace_back("C:\\data\\g" + std::to_string(number) + "\\f" + std::to_string(i),
                             0, std::nullopt, static_cast<std::uint32_t>(i));
    return g;
}

void write(const QDir &dir, const QString &name, const QByteArray &content)
{
    QFile f(dir.filePath(name));
    QVERIFY(f.open(QIODevice::WriteOnly) && f.write(content) == content.size());
}

// Two equal files of zeros. Resizing sets their size without writing the data.
void makeLargePair(const QDir &dir, qint64 size)
{
    for (const char *name : {"1", "2"}) {
        QFile f(dir.filePath(name));
        QVERIFY(f.open(QIODevice::WriteOnly) && f.resize(size));
    }
}

bool waitUntilDone(const ScanViewModel &vm)
{
    return QTest::qWaitFor([&] { return !vm.busy(); }, 30'000);
}

} // namespace

class TestViewModels : public QObject {
    Q_OBJECT

private Q_SLOTS:
    void initTestCase() { QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates)); }
    void init() { QVERIFY(dir_.emplace().isValid()); }

    void rows()
    {
        DuplicatesModel model;
        const QAbstractItemModelTester tester(&model);
        QSignalSpy counts(&model, &DuplicatesModel::countChanged);

        dupes::Group first = makeGroup(1, 3);
        first.files[1].physical = first.files[0].physical; // a hard link
        first.files[0].mtime = fileTime(QDateTime(QDate(2001, 7, 1), QTime(9, 30)));
        first.physical_count = 2;
        first.reclaimable = 2048;
        first.files[2].path = "C:\\\xe6\x97\xa5\xe6\x9c\xac";
        model.append({first, makeGroup(2, 2)});
        model.append({});
        QCOMPARE(model.count(), 7);
        QCOMPARE(counts.count(), 1);

        const auto at = [&](int row, int role) { return model.data(model.index(row), role); };
        QVERIFY(at(0, DuplicatesModel::IsHeaderRole).toBool());
        QCOMPARE(at(0, DuplicatesModel::TitleRole).toString(), "2 copies, 2.0 kB each");
        QCOMPARE(at(0, DuplicatesModel::DetailRole).toString(), "2.0 kB reclaimable");
        QVERIFY(!at(1, DuplicatesModel::IsHeaderRole).toBool());
        QCOMPARE(at(1, DuplicatesModel::NameRole).toString(), "f0");
        QCOMPARE(at(1, DuplicatesModel::FolderRole).toString(), "C:\\data\\g1\\");
        const QString modified = at(1, DuplicatesModel::ModifiedRole).toString();
        QVERIFY2(modified.contains("7/1/01") && modified.contains("9:30"), qPrintable(modified));
        QVERIFY(!at(1, DuplicatesModel::IsLinkRole).toBool());
        QVERIFY(at(2, DuplicatesModel::IsLinkRole).toBool());
        QVERIFY(!at(3, DuplicatesModel::IsLinkRole).toBool());
        QCOMPARE(at(3, DuplicatesModel::NameRole).toString(),
                 QString::fromUtf8("\xe6\x97\xa5\xe6\x9c\xac"));
        QVERIFY(at(4, DuplicatesModel::IsHeaderRole).toBool());

        QCOMPARE(model.pathAt(5), "C:\\data\\g2\\f0");
        for (int row : {-1, 0, 4, 7}) QVERIFY(!model.pathAt(row));
        model.clear();
        QCOMPARE(model.count(), 0);
        QVERIFY(!model.pathAt(1));
    }

    void fiftyThousandRows()
    {
        constexpr int groups = 12'500, files = 3, batch = 100; // 4 rows a group
        DuplicatesModel model;
        QSignalSpy inserts(&model, &QAbstractItemModel::rowsInserted);
        QElapsedTimer clock;
        clock.start();
        for (int g = 0; g < groups;) {
            std::vector<dupes::Group> part;
            for (int i = 0; i < batch; ++i) part.push_back(makeGroup(g++, files));
            model.append(std::move(part));
        }
        const qint64 filled = clock.restart();
        QCOMPARE(model.count(), 50'000);
        QCOMPARE(inserts.count(), groups / batch); // one signal a batch, not a row

        const QList<int> roles = model.roleNames().keys();
        for (int row = 0; row < model.count(); ++row) {
            const QModelIndex index = model.index(row);
            for (int role : roles) QVERIFY(model.data(index, role).isValid());
            QCOMPARE(index.data(DuplicatesModel::IsHeaderRole).toBool(), row % 4 == 0);
        }
        QCOMPARE(model.pathAt(49'999), "C:\\data\\g12499\\f2");
        qInfo("filled in %lld ms, read every role of every row in %lld ms", filled,
              clock.elapsed());
        QVERIFY(filled < 2000);

        const QAbstractItemModelTester tester(&model); // consistent at this size too
        model.append({makeGroup(groups, 2)});
        model.clear();
        QCOMPARE(model.count(), 0);
    }

    void scan()
    {
        const QDir dir(dir_->path());
        write(dir, "a", QByteArray(5000, 'x'));
        write(dir, "b", QByteArray(5000, 'x'));
        write(dir, "c", QByteArray(10, 'y'));
        write(dir, "d", QByteArray(10, 'y'));

        ScanViewModel vm;
        QSignalSpy can_start(&vm, &ScanViewModel::canStartChanged);
        QCOMPARE(vm.state(), State::Idle);
        QCOMPARE(vm.minSize(), 1024 * 1024);
        QVERIFY(!vm.canStart());
        vm.start(); // no folder yet
        QCOMPARE(vm.state(), State::Idle);
        vm.setFolder("   ");
        QVERIFY(!vm.canStart());

        vm.setFolderUrl(QUrl("https://example.com/x"));
        QCOMPARE(vm.folder(), "   ");
        vm.setFolderUrl(QUrl::fromLocalFile(dir.path()));
        QCOMPARE(vm.folder(), QDir::toNativeSeparators(dir.path()));
        QVERIFY(vm.canStart());
        QCOMPARE(can_start.count(), 1);

        vm.setMinSize(1000);
        vm.start();
        QVERIFY(vm.busy() && !vm.canStart());
        QVERIFY(!vm.statusText().isEmpty());
        vm.start(); // ignored while busy
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.state(), State::Finished);
        QVERIFY(vm.canStart() && !vm.progressKnown());
        QCOMPARE(vm.results()->count(), 3);
        QCOMPARE(vm.statusText(),
                 "Duplicate groups: 1. Reclaimable: 4.9 kB. Files listed: 4.");

        vm.setMinSize(-5);
        QCOMPARE(vm.minSize(), 1);
        vm.start(); // replaces the old results
        QCOMPARE(vm.results()->count(), 0);
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.results()->count(), 6);

        vm.setMinSize(1024 * 1024);
        vm.start();
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.statusText(), "No duplicates of 1.0 MB or larger found. Files listed: 4.");
    }

    void failure()
    {
        ScanViewModel vm;
        vm.setFolder(dir_->filePath("missing"));
        vm.start();
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.state(), State::Failed);
        QVERIFY(vm.statusText().contains("Can't read that folder"));
        QVERIFY(vm.canStart());

        write(QDir(dir_->path()), "a", "1"); // and it recovers
        vm.setFolder(dir_->path());
        vm.start();
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.state(), State::Finished);
    }

    void cancel()
    {
        // Large enough that the scan cannot finish before it is cancelled.
        makeLargePair(dir_->path(), 256 << 20);
        ScanViewModel vm;
        vm.cancel(); // nothing to cancel
        QCOMPARE(vm.state(), State::Idle);
        vm.setFolder(dir_->path());
        vm.start();
        vm.cancel();
        QVERIFY(vm.busy() && vm.cancelling());
        QCOMPARE(vm.statusText(), "Stopping...");
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.state(), State::Cancelled);
        QVERIFY(!vm.cancelling() && vm.canStart());
        QVERIFY(vm.statusText().startsWith("Stopped early"));

        vm.start();
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.state(), State::Finished);
        QCOMPARE(vm.results()->count(), 3);

        ScanViewModel abandoned; // destroyed while scanning
        abandoned.setFolder(dir_->path());
        abandoned.start();
    }

    void progress()
    {
        makeLargePair(dir_->path(), 512 << 20);
        ScanViewModel vm;
        double last = 0;
        int seen = 0;
        connect(&vm, &ScanViewModel::statusChanged, this, [&] {
            QVERIFY(vm.progress() >= 0 && vm.progress() <= 1);
            if (vm.progressKnown() && vm.statusText().startsWith("Step 3")) {
                QVERIFY(vm.progress() >= last);
                last = vm.progress();
                ++seen;
            }
        });
        vm.setFolder(dir_->path());
        vm.start();
        QVERIFY(waitUntilDone(vm));
        QVERIFY(seen > 0);
    }

    void reveal()
    {
        const QDir dir(dir_->path());
        write(dir, "a", "same");
        write(dir, "b", "same");
        QStringList opened;
        bool works = true;
        ScanViewModel vm([&](const QString &path) {
            opened << path;
            return works;
        });
        vm.setFolder(QDir::toNativeSeparators(dir.path()));
        vm.setMinSize(1);
        vm.start();
        QVERIFY(waitUntilDone(vm));
        vm.reveal(0); // the header
        vm.reveal(99);
        QVERIFY(opened.isEmpty());
        vm.reveal(2);
        QCOMPARE(opened, QStringList(QDir::toNativeSeparators(dir.filePath("b"))));
        QVERIFY(vm.notice().isEmpty());
        works = false;
        vm.reveal(1);
        QVERIFY(vm.notice().contains(QDir::toNativeSeparators(dir.filePath("a"))));
        works = true;
        vm.reveal(1);
        QVERIFY(vm.notice().isEmpty());
    }

    void selectionRows()
    {
        DuplicatesModel model;
        const QAbstractItemModelTester tester(&model);
        model.append({makeGroup(1, 3), makeGroup(2, 2)});
        const auto at = [&](int row, int role) { return model.data(model.index(row), role); };
        for (int row = 0; row < 7; ++row) QVERIFY(!at(row, DuplicatesModel::SelectedRole).toBool());

        QSignalSpy changes(&model, &QAbstractItemModel::dataChanged);
        for (int row : {-1, 0, 4, 7}) model.toggle(row); // headers and beyond
        QCOMPARE(changes.count(), 0);
        model.toggle(2);
        model.toggle(3);
        QCOMPARE(changes.count(), 2);
        QCOMPARE(changes[0][0].toModelIndex().row(), 1); // the files of the group, no others
        QCOMPARE(changes[0][1].toModelIndex().row(), 3);
        QVERIFY(at(2, DuplicatesModel::SelectedRole).toBool());
        QVERIFY(!at(1, DuplicatesModel::CanSelectRole).toBool());
        QCOMPARE(at(1, DuplicatesModel::NoteRole).toString(), "Last copy, stays");
        model.toggle(1);
        QVERIFY(!at(1, DuplicatesModel::SelectedRole).toBool());

        // One recycled, one changed: the group stays, and the rows follow.
        model.apply({{0, 1, dupes::RecycleStatus::recycled}, {0, 2, dupes::RecycleStatus::changed}});
        QCOMPARE(model.count(), 6);
        QCOMPARE(at(0, DuplicatesModel::TitleRole).toString(), "2 copies, 2.0 kB each");
        QCOMPARE(at(2, DuplicatesModel::NoteRole).toString(), "Changed since the scan");
        QCOMPARE(model.pathAt(2), "C:\\data\\g1\\f2");
        QCOMPARE(model.pathAt(5), "C:\\data\\g2\\f1");

        model.append({makeGroup(3, 2)});
        model.selectAllBut(dupes::Keep::newest);
        QCOMPARE(model.results().selected_files(), 2);
        model.clear();
        QCOMPARE(model.results().selected_files(), 0);
    }

    // With a stand-in for the Recycle Bin; test_recycle uses the real one.
    void recycle()
    {
        const QDir dir(dir_->path());
        for (const char *name : {"a", "b", "c"}) write(dir, name, "same");
        for (const char *name : {"x", "y"}) write(dir, name, "other content");
        QStringList asked;
        std::atomic<bool> wait = false;
        ScanViewModel vm([](const QString &) { return true; },
                         one_by_one([&](const std::string &path) -> dupes::RecycleResult {
                             while (wait) QThread::msleep(1);
                             asked << QString::fromStdString(path);
                             if (path.ends_with("b")) return {dupes::RecycleStatus::failed, {}};
                             QFile::remove(QString::fromStdString(path));
                             return {dupes::RecycleStatus::recycled, "bin"};
                         }));
        vm.recycle(); // nothing there yet
        QVERIFY(!vm.canSelect() && !vm.canRecycle());
        vm.setFolder(dir.path());
        vm.setMinSize(1);
        vm.start();
        vm.selectAllButNewest(); // ignored while scanning
        QVERIFY(waitUntilDone(vm));
        QVERIFY(vm.canSelect() && !vm.canRecycle());
        QCOMPARE(vm.selectionText(), "Nothing selected");
        vm.recycle(); // nothing selected
        QCOMPARE(vm.state(), State::Finished);

        // Larger groups come first: x and y in rows 1-2, then a, b, c in 4-6.
        for (int row : {1, 4, 5}) vm.toggleSelected(row);
        QCOMPARE(vm.selectionText(), "Selected files: 3, using 21 bytes");
        QVERIFY(vm.canRecycle());
        wait = true;
        vm.recycle();
        QCOMPARE(vm.state(), State::Recycling);
        QVERIFY(vm.busy() && !vm.canStart() && !vm.canRecycle() && !vm.canSelect());
        QVERIFY(vm.progressKnown() && vm.progress() == 0);
        QCOMPARE(vm.statusText(), "Moving to the Recycle Bin, 0 of 3");
        vm.clearSelection(); // all ignored meanwhile
        vm.toggleSelected(6);
        vm.recycle();
        vm.start();
        QCOMPARE(vm.results()->results().selected_files(), 3);
        wait = false;
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.state(), State::Finished);
        QCOMPARE(asked.size(), 3);
        QCOMPARE(vm.statusText(), "Files moved to the Recycle Bin: 2 of 3. Emptying it frees 17 bytes. "
                                  "Duplicate groups left: 1. Reclaimable: 4 bytes.");
        QVERIFY2(vm.notice().contains("Couldn't be moved") && vm.notice().contains(": 1."), qPrintable(vm.notice()));
        QCOMPARE(vm.results()->count(), 3);
        QVERIFY(!vm.canRecycle() && vm.canStart());

        // Now b cannot be selected, and c changes behind the app's back.
        vm.selectAllButOldest();
        QCOMPARE(vm.results()->results().selected_files(), 1);
        write(dir, "b", "edited");
        vm.recycle();
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(asked.size(), 3); // so c was not touched
        QVERIFY(dir.exists("c"));
        QVERIFY2(vm.notice().contains("changed since the scan: 1."), qPrintable(vm.notice()));

        vm.start(); // a new scan starts afresh
        QVERIFY(vm.notice().isEmpty());
        QVERIFY(waitUntilDone(vm));
        QCOMPARE(vm.statusText(), "No duplicates found. Files listed: 3.");
    }

    void cancelRecycling()
    {
        const QDir dir(dir_->path());
        for (int i = 0; i < 20; ++i) write(dir, QString::number(i), "same");
        std::atomic<bool> wait = true;
        ScanViewModel vm([](const QString &) { return true; },
                         one_by_one([&](const std::string &path) -> dupes::RecycleResult {
                             while (wait) QThread::msleep(1);
                             QFile::remove(QString::fromStdString(path));
                             return {dupes::RecycleStatus::recycled, "bin"};
                         }));
        vm.setFolder(dir.path());
        vm.setMinSize(1);
        vm.start();
        QVERIFY(waitUntilDone(vm));
        vm.selectAllButNewest();
        vm.recycle();
        vm.cancel();
        QVERIFY(vm.busy() && vm.cancelling());
        QCOMPARE(vm.statusText(), "Stopping...");
        wait = false;
        QVERIFY(waitUntilDone(vm));
        const int left = static_cast<int>(dir.entryList(QDir::Files).size());
        QVERIFY(left >= 19); // at most the file in hand
        QCOMPARE(vm.results()->count(), left + 1);
        QVERIFY2(vm.statusText().startsWith("Stopped. Files moved to the Recycle Bin: "), qPrintable(vm.statusText()));
    }

private:
    std::optional<QTemporaryDir> dir_;
};

// Qt's logger prints nothing here when its output is piped, as under ctest, so
// have it log to a file and print that.
int main(int argc, char *argv[])
{
    QCoreApplication app(argc, argv);
    TestViewModels tests;
    QStringList arguments = QCoreApplication::arguments();
    if (arguments.contains("-o")) return QTest::qExec(&tests, arguments);

    const QTemporaryDir dir;
    QFile log(dir.filePath("log.txt"));
    const int failures = QTest::qExec(&tests, arguments << "-o" << log.fileName() + ",txt");
    if (log.open(QIODevice::ReadOnly)) std::fputs(log.readAll().constData(), stdout);
    return failures;
}
#include "test_viewmodels.moc"
