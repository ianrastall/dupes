#include "duplicates_model.hpp"

#include "text.hpp"

#include <QDateTime>
#include <QLocale>

#include <iterator>
#include <string_view>
#include <utility>

namespace dupes {

namespace {

QString modifiedText(std::int64_t filetime)
{
    constexpr std::int64_t ticks_per_ms = 10'000, epoch_gap_ms = 11'644'473'600'000;
    const auto time = QDateTime::fromMSecsSinceEpoch(filetime / ticks_per_ms - epoch_gap_ms);
    return QLocale().toString(time, QLocale::ShortFormat);
}

QString noteText(const Results &results, std::size_t group, std::size_t file)
{
    switch (results.note(group, file)) {
    case FileNote::protected_file: return DuplicatesModel::tr("Windows or program file");
    case FileNote::changed: return DuplicatesModel::tr("Changed since the scan");
    case FileNote::not_recyclable: return DuplicatesModel::tr("Can't be recycled");
    case FileNote::none: break;
    }
    return results.can_select(group, file) ? QString() : DuplicatesModel::tr("Last copy, stays");
}

} // namespace

int DuplicatesModel::rowCount(const QModelIndex &parent) const
{
    return parent.isValid() ? 0 : count();
}

QHash<int, QByteArray> DuplicatesModel::roleNames() const
{
    return {{IsHeaderRole, "isHeader"}, {TitleRole, "title"},       {DetailRole, "detail"},
            {NameRole, "name"},         {FolderRole, "folder"},     {ModifiedRole, "modified"},
            {IsLinkRole, "isLink"},     {SelectedRole, "selected"}, {CanSelectRole, "canSelect"},
            {NoteRole, "note"}};
}

QVariant DuplicatesModel::data(const QModelIndex &index, int role) const
{
    if (!checkIndex(index, CheckIndexOption::IndexIsValid)) return {};
    const Row row = rows_[static_cast<std::size_t>(index.row())];
    const auto g = static_cast<std::size_t>(row.group);
    const Group &group = results_.groups()[g];

    if (role == IsHeaderRole) return row.file == header;
    if (row.file == header) {
        switch (role) {
        case Qt::DisplayRole:
        case TitleRole:
            return tr("%1 copies, %2 each")
                .arg(numberText(group.physical_count), sizeText(group.size));
        case DetailRole: return tr("%1 reclaimable").arg(sizeText(group.reclaimable));
        case NameRole:
        case FolderRole:
        case ModifiedRole:
        case NoteRole: return QString();
        case IsLinkRole:
        case SelectedRole:
        case CanSelectRole: return false;
        default: return {};
        }
    }

    const auto i = static_cast<std::size_t>(row.file);
    const File &file = group.files[i];
    const std::size_t slash = file.path.find_last_of('\\');
    const std::size_t name = slash == std::string::npos ? 0 : slash + 1;
    switch (role) {
    case Qt::DisplayRole: return QString::fromUtf8(file.path);
    case NameRole: return QString::fromUtf8(std::string_view(file.path).substr(name));
    case FolderRole: return QString::fromUtf8(std::string_view(file.path).substr(0, name));
    case ModifiedRole: return modifiedText(file.mtime);
    case IsLinkRole: return i > 0 && group.files[i - 1].physical == file.physical;
    case SelectedRole: return results_.selected(g, i);
    case CanSelectRole: return results_.can_select(g, i);
    case NoteRole: return noteText(results_, g, i);
    case TitleRole:
    case DetailRole: return QString();
    default: return {};
    }
}

void DuplicatesModel::addRows(std::size_t first_group)
{
    const std::vector<Group> &groups = results_.groups();
    for (std::size_t g = first_group; g < groups.size(); ++g) {
        rows_.push_back({static_cast<int>(g), header});
        for (int file = 0; file < std::ssize(groups[g].files); ++file)
            rows_.push_back({static_cast<int>(g), file});
    }
}

void DuplicatesModel::append(std::vector<Group> groups)
{
    if (groups.empty()) return;
    std::size_t added = groups.size();
    for (const Group &group : groups) added += group.files.size();
    const std::size_t first_group = results_.groups().size();

    beginInsertRows({}, count(), count() + static_cast<int>(added) - 1);
    results_.append(std::move(groups));
    addRows(first_group);
    endInsertRows();
    Q_EMIT countChanged();
}

void DuplicatesModel::clear()
{
    if (rows_.empty()) return;
    beginResetModel();
    rows_.clear();
    results_.clear();
    endResetModel();
    Q_EMIT countChanged();
    Q_EMIT selectionChanged();
}

const DuplicatesModel::Row *DuplicatesModel::fileRow(int row) const
{
    if (row < 0 || row >= count()) return nullptr;
    const Row &r = rows_[static_cast<std::size_t>(row)];
    return r.file == header ? nullptr : &r;
}

void DuplicatesModel::selectionChangedIn(int first, int last)
{
    Q_EMIT dataChanged(index(first), index(last), {SelectedRole, CanSelectRole, NoteRole});
    Q_EMIT selectionChanged();
}

void DuplicatesModel::select(int row, bool on)
{
    const Row *r = fileRow(row);
    const auto group = static_cast<std::size_t>(r ? r->group : 0);
    if (!r || !results_.select(group, static_cast<std::size_t>(r->file), on)) return;
    // Whether the other files of the group can be selected may have changed too.
    const int first = row - r->file;
    selectionChangedIn(first, first + static_cast<int>(results_.groups()[group].files.size()) - 1);
}

void DuplicatesModel::toggle(int row)
{
    if (const Row *r = fileRow(row))
        select(row, !results_.selected(static_cast<std::size_t>(r->group),
                                       static_cast<std::size_t>(r->file)));
}

void DuplicatesModel::selectAllBut(Keep keep)
{
    if (rows_.empty()) return;
    results_.select_all_but(keep);
    selectionChangedIn(0, count() - 1);
}

void DuplicatesModel::clearSelection()
{
    if (rows_.empty()) return;
    results_.clear_selection();
    selectionChangedIn(0, count() - 1);
}

std::uint64_t DuplicatesModel::apply(const std::vector<RecycleReport> &reports)
{
    beginResetModel();
    const std::uint64_t freed = results_.apply(reports);
    rows_.clear();
    addRows(0);
    endResetModel();
    Q_EMIT countChanged();
    Q_EMIT selectionChanged();
    return freed;
}

std::optional<QString> DuplicatesModel::pathAt(int row) const
{
    const Row *r = fileRow(row);
    if (!r) return std::nullopt;
    const Group &group = results_.groups()[static_cast<std::size_t>(r->group)];
    return QString::fromUtf8(group.files[static_cast<std::size_t>(r->file)].path);
}

} // namespace dupes
