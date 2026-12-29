// The duplicates found, and which of them are selected for recycling.
#pragma once

#include "dupes/recycle_session.hpp"
#include "dupes/scan_session.hpp"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string_view>
#include <vector>

namespace dupes {

// Why a file cannot be selected.
enum class FileNote : std::uint8_t {
    none,
    protected_file, // it belongs to Windows or an installed program
    changed,        // it is no longer as it was scanned, so it is no copy either
    not_recyclable, // an attempt showed that it cannot go to the Recycle Bin
};

enum class Keep { newest, oldest };

// Nothing starts out selected, and in every group at least one file that can
// serve as the remaining copy always stays unselected.
class Results {
public:
    using IsProtected = std::function<bool(std::string_view path)>;

    explicit Results(IsProtected is_protected = is_protected_path);

    void append(std::vector<Group> groups);
    void clear();

    const std::vector<Group> &groups() const { return groups_; }

    // group and file are indices, here and below.
    bool selected(std::size_t group, std::size_t file) const;
    FileNote note(std::size_t group, std::size_t file) const;
    // True for a selected file too, since that can be undone.
    bool can_select(std::size_t group, std::size_t file) const;

    // False, and no change, if the file cannot be selected.
    bool select(std::size_t group, std::size_t file, bool on);
    // In each group, selects everything but one file and its hard links.
    void select_all_but(Keep keep);
    void clear_selection();

    std::uint64_t selected_files() const { return selected_files_; }
    // Space held by the selected files. Hard links hold none of their own, so
    // they count only once every link found is selected.
    std::uint64_t selected_bytes() const { return selected_bytes_; }

    std::vector<RecycleJob> jobs() const;

    // Takes in what became of the jobs: drops recycled files, and groups with
    // no duplicates left; notes the others. Returns the space the recycled
    // files held.
    std::uint64_t apply(const std::vector<RecycleReport> &reports);

private:
    struct State {
        bool selected = false;
        FileNote note = FileNote::none;
    };

    bool can_stay(std::size_t group, std::size_t file) const;
    void count(std::size_t group, bool add);

    IsProtected is_protected_;
    std::vector<Group> groups_;
    std::vector<std::vector<State>> states_; // one for each file of each group
    std::uint64_t selected_files_ = 0;
    std::uint64_t selected_bytes_ = 0;
};

} // namespace dupes
