#include "dupes/results.hpp"

#include <algorithm>
#include <utility>

namespace dupes {

Results::Results(IsProtected is_protected) : is_protected_(std::move(is_protected)) {}

void Results::append(std::vector<Group> groups)
{
    for (Group &group : groups) {
        std::vector<State> states(group.files.size());
        for (std::size_t f = 0; f < states.size(); ++f)
            if (is_protected_(group.files[f].path)) states[f].note = FileNote::protected_file;
        states_.push_back(std::move(states));
        groups_.push_back(std::move(group));
    }
}

void Results::clear()
{
    groups_.clear();
    states_.clear();
    selected_files_ = selected_bytes_ = 0;
}

bool Results::selected(std::size_t group, std::size_t file) const
{
    return states_[group][file].selected;
}

FileNote Results::note(std::size_t group, std::size_t file) const
{
    return states_[group][file].note;
}

bool Results::can_stay(std::size_t group, std::size_t file) const
{
    const State &state = states_[group][file];
    return !state.selected && state.note != FileNote::changed;
}

bool Results::can_select(std::size_t group, std::size_t file) const
{
    const State &state = states_[group][file];
    if (state.selected) return true;
    if (state.note != FileNote::none) return false;
    for (std::size_t f = 0; f < states_[group].size(); ++f)
        if (f != file && can_stay(group, f)) return true;
    return false;
}

// Adds a group's share to the totals, or takes it out.
void Results::count(std::size_t group, bool add)
{
    const Group &g = groups_[group];
    std::uint64_t files = 0, bytes = 0;
    for (std::size_t f = 0; f < g.files.size();) { // hard links are adjacent
        const std::uint32_t physical = g.files[f].physical;
        bool all = true;
        for (; f < g.files.size() && g.files[f].physical == physical; ++f) {
            files += states_[group][f].selected;
            all = all && states_[group][f].selected;
        }
        if (all) bytes += g.size;
    }
    selected_files_ = add ? selected_files_ + files : selected_files_ - files;
    selected_bytes_ = add ? selected_bytes_ + bytes : selected_bytes_ - bytes;
}

bool Results::select(std::size_t group, std::size_t file, bool on)
{
    if (on && !can_select(group, file)) return false;
    count(group, false);
    states_[group][file].selected = on;
    count(group, true);
    return true;
}

void Results::clear_selection()
{
    for (std::vector<State> &states : states_)
        for (State &state : states) state.selected = false;
    selected_files_ = selected_bytes_ = 0;
}

void Results::select_all_but(Keep keep)
{
    clear_selection();
    for (std::size_t g = 0; g < groups_.size(); ++g) {
        const std::vector<File> &files = groups_[g].files;
        const File *kept = nullptr;
        for (std::size_t f = 0; f < files.size(); ++f) {
            if (!can_stay(g, f)) continue;
            const bool better = kept && (keep == Keep::newest ? files[f].mtime > kept->mtime
                                                              : files[f].mtime < kept->mtime);
            if (!kept || better) kept = &files[f];
        }
        if (!kept) continue;
        for (std::size_t f = 0; f < files.size(); ++f)
            states_[g][f].selected =
                states_[g][f].note == FileNote::none && files[f].physical != kept->physical;
        count(g, true);
    }
}

std::vector<RecycleJob> Results::jobs() const
{
    std::vector<RecycleJob> jobs;
    for (std::size_t g = 0; g < groups_.size(); ++g) {
        RecycleJob job{g, groups_[g].size, {}, {}};
        for (std::size_t f = 0; f < groups_[g].files.size(); ++f) {
            if (states_[g][f].selected) job.targets.push_back({f, groups_[g].files[f]});
            else if (can_stay(g, f)) job.keep.push_back(groups_[g].files[f]);
        }
        if (!job.targets.empty()) jobs.push_back(std::move(job));
    }
    return jobs;
}

std::uint64_t Results::apply(const std::vector<RecycleReport> &reports)
{
    std::vector<std::vector<bool>> gone(groups_.size());
    for (const RecycleReport &r : reports) {
        if (gone[r.group].empty()) gone[r.group].resize(groups_[r.group].files.size());
        State &state = states_[r.group][r.file];
        switch (r.status) {
        case RecycleStatus::recycled: gone[r.group][r.file] = true; break;
        case RecycleStatus::changed: state.note = FileNote::changed; break;
        case RecycleStatus::protected_file: state.note = FileNote::protected_file; break;
        case RecycleStatus::not_recyclable:
        case RecycleStatus::failed: state.note = FileNote::not_recyclable; break;
        case RecycleStatus::no_copy_left: // so the files meant to stay have changed
            for (std::size_t f = 0; f < states_[r.group].size(); ++f)
                if (can_stay(r.group, f)) states_[r.group][f].note = FileNote::changed;
            break;
        }
    }
    clear_selection();

    std::uint64_t freed = 0;
    std::size_t kept_groups = 0;
    for (std::size_t g = 0; g < groups_.size(); ++g) {
        Group &group = groups_[g];
        std::vector<State> &states = states_[g];
        if (!gone[g].empty()) {
            std::vector<File> files;
            std::vector<State> left;
            std::uint32_t physical_left = 0;
            for (std::size_t f = 0; f < group.files.size();) {
                const std::uint32_t physical = group.files[f].physical;
                const std::size_t before = files.size();
                for (; f < group.files.size() && group.files[f].physical == physical; ++f) {
                    if (gone[g][f]) continue;
                    files.push_back(std::move(group.files[f]));
                    left.push_back(states[f]);
                }
                if (files.size() == before) freed += group.size;
                else ++physical_left;
            }
            group.files = std::move(files);
            states = std::move(left);
            group.physical_count = physical_left;
            group.reclaimable = physical_left ? group.size * (physical_left - 1) : 0;
            if (physical_left < 2) continue; // no duplicates any more
        }
        if (kept_groups != g) {
            groups_[kept_groups] = std::move(group);
            states_[kept_groups] = std::move(states);
        }
        ++kept_groups;
    }
    groups_.resize(kept_groups);
    states_.resize(kept_groups);
    return freed;
}

} // namespace dupes
