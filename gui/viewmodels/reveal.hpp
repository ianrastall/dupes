#pragma once

#include <QString>

namespace dupes {

// Opens the file's folder in Explorer with the file selected. False if that
// fails, for example because the file is gone.
bool revealInExplorer(const QString &path);

} // namespace dupes
