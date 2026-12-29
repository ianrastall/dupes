// Numbers and sizes as shown to the user.
#pragma once

#include <QLocale>
#include <QString>

#include <cstdint>

namespace dupes {

inline QString numberText(std::uint64_t n) { return QLocale().toString(qulonglong{n}); }

inline QString sizeText(std::uint64_t bytes)
{
    return QLocale().formattedDataSize(static_cast<qint64>(bytes), 1,
                                       QLocale::DataSizeTraditionalFormat);
}

} // namespace dupes
