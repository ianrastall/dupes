#include "reveal.hpp"

#include <QDir>

#include <windows.h>
#include <objbase.h>
#include <shlobj.h>

namespace dupes {

bool revealInExplorer(const QString &path)
{
    const std::wstring native = QDir::toNativeSeparators(path).toStdWString();
    const HRESULT init =
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    PIDLIST_ABSOLUTE item = nullptr;
    HRESULT hr = SHParseDisplayName(native.c_str(), nullptr, &item, 0, nullptr);
    if (SUCCEEDED(hr)) {
        hr = SHOpenFolderAndSelectItems(item, 0, nullptr, 0);
        CoTaskMemFree(item);
    }
    if (SUCCEEDED(init)) CoUninitialize();
    return SUCCEEDED(hr);
}

} // namespace dupes
