#include "dupes/recycle_session.hpp"

#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>

#include <algorithm>
#include <deque>
#include <exception>
#include <map>
#include <span>
#include <string>
#include <utility>
#include <vector>

namespace dupes {

namespace {

std::wstring to_wide(std::string_view s)
{
    const int size = static_cast<int>(s.size());
    const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), size, nullptr, 0);
    std::wstring w(static_cast<std::size_t>(n), L'\0');
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), size, w.data(), n);
    return w;
}

std::string to_utf8(std::wstring_view w)
{
    const int size = static_cast<int>(w.size());
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.data(), size, nullptr, 0, nullptr, nullptr);
    std::string s(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), size, s.data(), n, nullptr, nullptr);
    return s;
}

bool same_text(std::wstring_view a, std::wstring_view b)
{
    return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(),
                                static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
}

std::vector<std::wstring> find_protected_folders()
{
    std::vector<std::wstring> folders;
    for (const KNOWNFOLDERID &id :
         {FOLDERID_Windows, FOLDERID_ProgramFiles, FOLDERID_ProgramFilesX86}) {
        PWSTR path = nullptr;
        if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DEFAULT, nullptr, &path)))
            folders.emplace_back(path);
        CoTaskMemFree(path);
    }
    return folders;
}

bool in_protected_folder(std::wstring_view path)
{
    static const std::vector<std::wstring> folders = find_protected_folders();
    if (path.starts_with(L"\\\\?\\") && !path.starts_with(L"\\\\?\\UNC\\")) path.remove_prefix(4);
    for (const std::wstring &folder : folders) {
        if (path.size() < folder.size() || !same_text(path.substr(0, folder.size()), folder))
            continue;
        if (path.size() == folder.size() || path[folder.size()] == L'\\') return true;
    }
    return false;
}

// As in_protected_folder(), but also sees through links and substituted drives.
bool is_protected(const std::wstring &path)
{
    if (in_protected_folder(path)) return true;

    const std::wstring native = path.starts_with(L"\\\\") ? path : L"\\\\?\\" + path;
    HANDLE h = CreateFileW(native.c_str(), FILE_READ_ATTRIBUTES,
                           FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                           OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false; // then it cannot be recycled either
    std::wstring real(32768, L'\0');
    const DWORD n = GetFinalPathNameByHandleW(h, real.data(), static_cast<DWORD>(real.size()),
                                              FILE_NAME_NORMALIZED | VOLUME_NAME_DOS);
    CloseHandle(h);
    if (n == 0 || n >= real.size()) return false;
    real.resize(n);
    return in_protected_folder(real);
}

// The shell quietly drops trailing dots and spaces, and would then act on
// another file than the one named.
bool shell_would_rename(std::wstring_view path)
{
    for (std::size_t i = 1; i <= path.size(); ++i) {
        const bool ends = i == path.size() || path[i] == L'\\';
        if (ends && (path[i - 1] == L'.' || path[i - 1] == L' ')) return true;
    }
    return false;
}

// How much room the Recycle Bins have. Asking Windows takes long if a bin holds
// much, so this asks once per drive and then keeps count.
class BinSpace {
public:
    // Whether the file fits beside what is there. If so, its room is taken.
    bool take(const std::wstring &path)
    {
        WIN32_FILE_ATTRIBUTE_DATA file{};
        wchar_t mount[MAX_PATH];
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &file) ||
            !GetVolumePathNameW(path.c_str(), mount, MAX_PATH))
            return false;
        const auto [it, first] = free_.try_emplace(mount, 0);
        if (first) it->second = free_space(mount);
        const std::uint64_t size = (std::uint64_t{file.nFileSizeHigh} << 32) | file.nFileSizeLow;
        if (!it->second || size > *it->second) return false;
        *it->second -= size;
        return true;
    }

private:
    static std::optional<std::uint64_t> free_space(const wchar_t *mount)
    {
        wchar_t volume[MAX_PATH]; // "\\?\Volume{...}\"
        if (!GetVolumeNameForVolumeMountPointW(mount, volume, MAX_PATH))
            return {}; // for one, network drives, which have no bin
        std::wstring key = volume;
        const std::size_t brace = key.find(L'{');
        if (brace == std::wstring::npos) return {};
        key = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\BitBucket\\Volume\\" +
              key.substr(brace, key.size() - brace - 1);
        const auto setting = [&](const wchar_t *name, DWORD &value) {
            DWORD size = sizeof value;
            return RegGetValueW(HKEY_CURRENT_USER, key.c_str(), name, RRF_RT_REG_DWORD, nullptr,
                                &value, &size) == ERROR_SUCCESS;
        };
        DWORD off = 0, limit_mb = 0;
        if (setting(L"NukeOnDelete", off) && off) return {};
        std::uint64_t limit = 0;
        if (setting(L"MaxCapacity", limit_mb)) {
            limit = std::uint64_t{limit_mb} << 20;
        } else { // not used yet: Windows will set 5% of the drive
            ULARGE_INTEGER total;
            if (!GetDiskFreeSpaceExW(mount, nullptr, &total, nullptr)) return {};
            limit = total.QuadPart / 20;
        }

        SHQUERYRBINFO bin{};
        bin.cbSize = sizeof bin;
        if (FAILED(SHQueryRecycleBinW(mount, &bin))) return {};
        const auto used = static_cast<std::uint64_t>(bin.i64Size);
        if (used > limit) return {};
        return limit - used;
    }

    std::map<std::wstring, std::optional<std::uint64_t>> free_; // by drive; empty: no bin to use
};

template <typename T>
class ComPtr {
public:
    ComPtr() = default;
    ComPtr(const ComPtr &) = delete;
    ComPtr &operator=(const ComPtr &) = delete;
    ~ComPtr()
    {
        if (p_) p_->Release();
    }
    T *operator->() const { return p_; }
    T *get() const { return p_; }
    void swap(ComPtr &other) noexcept { std::swap(p_, other.p_); }
    void **out() { return reinterpret_cast<void **>(&p_); }
    explicit operator bool() const { return p_ != nullptr; }

private:
    T *p_ = nullptr;
};

struct ComThread {
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    ComThread() = default;
    ComThread(const ComThread &) = delete;
    ComThread &operator=(const ComThread &) = delete;
    ~ComThread()
    {
        if (SUCCEEDED(hr)) CoUninitialize();
    }
};

// What the files of one operation have in common.
struct Batch {
    const BeforeRecycling &before;
    const AfterRecycling &after;
    BinSpace space;
    bool stopped = false;
    std::exception_ptr error; // must not pass through the shell's code
};

// Watches over one file of an operation. The shell handles one file at a time:
// it asks here, moves the file, tells the outcome, and only then goes on. So
// these are the last checks. If they fail, or the shell says that it would not
// use the Recycle Bin, this refuses. That ends the whole operation, by design of
// the shell, and those not reached yet need another one.
class Watcher final : public IFileOperationProgressSink {
public:
    Watcher(Batch &batch, std::size_t index, std::wstring path)
        : batch_(batch), index_(index), path_(std::move(path))
    {
    }
    Watcher(const Watcher &) = delete;
    Watcher &operator=(const Watcher &) = delete;
    ~Watcher() = default;

    std::size_t index() const { return index_; }
    const std::wstring &path() const { return path_; }
    bool settled() const { return settled_; }

    void settle(RecycleResult result)
    {
        settled_ = true;
        batch_.after(index_, std::move(result));
    }

    // Asks the caller first. False if the file is not to be touched.
    bool wanted()
    {
        switch (batch_.before(index_)) {
        case Go::ahead: return true;
        case Go::skip: settled_ = true; break;
        case Go::stop: batch_.stopped = true; break;
        }
        return false;
    }

    STDMETHODIMP PreDeleteItem(DWORD flags, IShellItem *) override
    {
        try {
            if (!wanted()) return E_ABORT;
            if (is_protected(path_)) {
                settle({RecycleStatus::protected_file, {}});
            } else if (!(flags & TSF_DELETE_RECYCLE_IF_POSSIBLE) || !batch_.space.take(path_)) {
                settle({RecycleStatus::not_recyclable, {}});
            } else {
                passed_ = true;
                return S_OK;
            }
        } catch (...) {
            batch_.error = std::current_exception();
        }
        return E_ABORT;
    }
    STDMETHODIMP PostDeleteItem(DWORD, IShellItem *, HRESULT hr, IShellItem *created) override
    {
        if (!passed_ || settled_) return S_OK; // refused above
        PWSTR bin_path = nullptr;
        if (SUCCEEDED(hr) && created) created->GetDisplayName(SIGDN_FILESYSPATH, &bin_path);
        try {
            if (bin_path) settle({RecycleStatus::recycled, to_utf8(bin_path)});
            else settle({});
        } catch (...) {
            batch_.error = std::current_exception();
        }
        CoTaskMemFree(bin_path);
        return batch_.error ? E_ABORT : S_OK;
    }

    // Lives for longer than the operation, so nothing to count.
    STDMETHODIMP QueryInterface(REFIID iid, void **out) override
    {
        const bool known = iid == IID_IUnknown || iid == IID_IFileOperationProgressSink;
        *out = known ? static_cast<IFileOperationProgressSink *>(this) : nullptr;
        return known ? S_OK : E_NOINTERFACE;
    }
    STDMETHODIMP_(ULONG) AddRef() override { return 2; }
    STDMETHODIMP_(ULONG) Release() override { return 1; }

    STDMETHODIMP StartOperations() override { return S_OK; }
    STDMETHODIMP FinishOperations(HRESULT) override { return S_OK; }
    STDMETHODIMP PreRenameItem(DWORD, IShellItem *, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostRenameItem(DWORD, IShellItem *, LPCWSTR, HRESULT, IShellItem *) override
    {
        return S_OK;
    }
    STDMETHODIMP PreMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostMoveItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT,
                              IShellItem *) override
    {
        return S_OK;
    }
    STDMETHODIMP PreCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostCopyItem(DWORD, IShellItem *, IShellItem *, LPCWSTR, HRESULT,
                              IShellItem *) override
    {
        return S_OK;
    }
    STDMETHODIMP PreNewItem(DWORD, IShellItem *, LPCWSTR) override { return S_OK; }
    STDMETHODIMP PostNewItem(DWORD, IShellItem *, LPCWSTR, LPCWSTR, DWORD, HRESULT,
                             IShellItem *) override
    {
        return S_OK;
    }
    STDMETHODIMP UpdateProgress(UINT, UINT) override { return S_OK; }
    STDMETHODIMP ResetTimer() override { return S_OK; }
    STDMETHODIMP PauseTimer() override { return S_OK; }
    STDMETHODIMP ResumeTimer() override { return S_OK; }

private:
    Batch &batch_;
    const std::size_t index_;
    const std::wstring path_;
    bool passed_ = false;
    bool settled_ = false; // reported, or not wanted
};

// Finds files for the shell. Going by way of the folder is many times faster
// than having the shell take a whole path apart for each file.
class ItemFinder {
public:
    // Null if the shell cannot be trusted with the file.
    void find(const std::wstring &path, ComPtr<IShellItem> &item)
    {
        const std::size_t slash = path.rfind(L'\\');
        if (slash == std::wstring::npos || path.size() >= MAX_PATH || shell_would_rename(path))
            return;
        const auto [it, first] = folders_.try_emplace(path.substr(0, slash + 1));
        ComPtr<IShellItem> &folder = it->second;
        if (first)
            SHCreateItemFromParsingName(it->first.c_str(), nullptr, IID_IShellItem, folder.out());
        ComPtr<IShellItem> found;
        if (!folder || FAILED(SHCreateItemFromRelativeName(folder.get(), path.c_str() + slash + 1,
                                                           nullptr, IID_IShellItem, found.out())))
            return;

        // Whatever else the shell may do to a name, act only on the very same file.
        PWSTR parsed = nullptr;
        if (SUCCEEDED(found->GetDisplayName(SIGDN_FILESYSPATH, &parsed)) && same_text(parsed, path))
            item.swap(found);
        CoTaskMemFree(parsed);
    }

private:
    std::map<std::wstring, ComPtr<IShellItem>> folders_;
};

// Recycles files in one go, as far as it gets. Settles at least one of them,
// unless told to stop.
void recycle_batch(Batch &batch, std::deque<Watcher> &files, ItemFinder &finder)
{
    // FOF_WANTNUKEWARNING is the last net: should Windows be about to delete the
    // file for good after all, it asks the user first.
    constexpr DWORD flags = FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_SILENT |
                            FOF_WANTNUKEWARNING | FOF_NO_CONNECTED_ELEMENTS |
                            FOFX_RECYCLEONDELETE | FOFX_EARLYFAILURE;
    ComPtr<IFileOperation> operation;
    const bool ready = SUCCEEDED(CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL,
                                                  IID_IFileOperation, operation.out())) &&
                       SUCCEEDED(operation->SetOperationFlags(flags));

    std::vector<Watcher *> queued;
    for (Watcher &file : files) {
        if (file.settled()) continue;
        ComPtr<IShellItem> item;
        RecycleStatus refusal = RecycleStatus::not_recyclable;
        if (in_protected_folder(file.path())) refusal = RecycleStatus::protected_file;
        else finder.find(file.path(), item);
        if (item && !ready) refusal = RecycleStatus::failed;
        if (item && ready && SUCCEEDED(operation->DeleteItem(item.get(), &file))) {
            queued.push_back(&file);
            continue;
        }
        if (file.wanted()) file.settle({refusal, {}});
        if (batch.stopped) return;
    }
    if (queued.empty()) return;

    operation->PerformOperations(); // the watchers hear of each outcome
    if (batch.error) std::rethrow_exception(batch.error);
    if (batch.stopped) return;
    if (std::ranges::none_of(queued, &Watcher::settled)) queued.front()->settle({});
}

} // namespace

void recycle_files(std::span<const std::string> paths, const BeforeRecycling &before,
                   const AfterRecycling &after)
{
    // More at once would hardly be faster, but would count on the room in the
    // Recycle Bin for longer without asking again.
    constexpr std::size_t batch_size = 64;

    const ComThread com;
    ItemFinder finder;
    for (std::size_t start = 0; start < paths.size(); start += batch_size) {
        std::deque<Watcher> files;
        Batch batch{before, after, {}, false, {}};
        for (std::size_t i = start; i < std::min(start + batch_size, paths.size()); ++i)
            files.emplace_back(batch, i, to_wide(paths[i]));
        while (!std::ranges::all_of(files, &Watcher::settled)) {
            recycle_batch(batch, files, finder);
            if (batch.stopped) return;
        }
    }
}

RecycleResult recycle_file(const std::string &path) noexcept
{
    RecycleResult result;
    try {
        recycle_files({&path, 1}, [](std::size_t) { return Go::ahead; },
                      [&](std::size_t, RecycleResult r) { result = std::move(r); });
    } catch (const std::exception &) {
        // Nothing was done if there is no result.
    }
    return result;
}

bool fits_in_recycle_bin(const std::string &path) { return BinSpace().take(to_wide(path)); }

bool is_protected_path(std::string_view path) { return in_protected_folder(to_wide(path)); }

bool is_protected_file(const std::string &path) { return is_protected(to_wide(path)); }

} // namespace dupes
