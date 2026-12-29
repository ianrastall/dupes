// Makes the view models available to QML, so that they need not know about it.
#pragma once

#include "scan_view_model.hpp"

#include <QtQml/qqmlregistration.h>

struct ScanViewModelForQml {
    Q_GADGET
    QML_FOREIGN(dupes::ScanViewModel)
    QML_NAMED_ELEMENT(ScanViewModel)
};

struct DuplicatesModelForQml {
    Q_GADGET
    QML_FOREIGN(dupes::DuplicatesModel)
    QML_NAMED_ELEMENT(DuplicatesModel)
    QML_UNCREATABLE("Use ScanViewModel.results.")
};
