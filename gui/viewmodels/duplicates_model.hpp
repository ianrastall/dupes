#pragma once

#include "dupes/results.hpp"
#include "dupes/scan_session.hpp"

#include <QAbstractListModel>
#include <QString>

#include <optional>
#include <vector>

namespace dupes {

// The results as one flat list: a header row for each group, followed by a row
// for each of its files. Flat, so that a view can create only visible rows.
class DuplicatesModel : public QAbstractListModel {
    Q_OBJECT
    Q_PROPERTY(int count READ count NOTIFY countChanged)

public:
    enum Role {
        IsHeaderRole = Qt::UserRole + 1,
        TitleRole,    // header: "3 copies, 1.2 MB each"
        DetailRole,   // header: "2.4 MB reclaimable"
        NameRole,     // file
        FolderRole,   // file
        ModifiedRole, // file
        IsLinkRole,   // file: a hard link to the file in the row above
        SelectedRole,  // file: to be recycled
        CanSelectRole, // file
        NoteRole,      // file: why it cannot be selected, or empty
    };

    using QAbstractListModel::QAbstractListModel;

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    int count() const { return static_cast<int>(rows_.size()); }
    void append(std::vector<Group> groups);
    void clear();

    // The full path of a file row; nothing for header or invalid rows.
    std::optional<QString> pathAt(int row) const;

    // Selection, see Results. Header and invalid rows are ignored.
    void select(int row, bool on);
    void toggle(int row);
    void selectAllBut(Keep keep);
    void clearSelection();
    std::uint64_t apply(const std::vector<RecycleReport> &reports);
    const Results &results() const { return results_; }

Q_SIGNALS:
    void countChanged();
    void selectionChanged();

private:
    static constexpr int header = -1;
    struct Row {
        int group;
        int file; // or header
    };

    const Row *fileRow(int row) const;
    void selectionChangedIn(int first, int last);
    void addRows(std::size_t first_group);

    Results results_;
    std::vector<Row> rows_;
};

} // namespace dupes
