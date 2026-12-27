// SPDX-License-Identifier: EUPL-1.2
#include "shell/program_icon.h"

#include <QString>

namespace hobel::shell {

QIcon programIcon() {
    QIcon icon;
    for (const int size : {16, 24, 32, 48, 64, 128, 256, 512})
        icon.addFile(QStringLiteral(":/icons/%1x%1/apps/hobelcam.png").arg(size), {size, size});
    return icon;
}

} // namespace hobel::shell
