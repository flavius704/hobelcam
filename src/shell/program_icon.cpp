// SPDX-License-Identifier: EUPL-1.2
#include "shell/program_icon.h"

#include <QPixmap>
#include <QString>

namespace hobel::shell {

QIcon programIcon() {
    QIcon icon;
    for (const int size : {16, 24, 32, 48, 64, 128, 256, 512})
        // Not by addFile(). It loads them late, and then a smaller one that is loaded already is
        // made larger on a sharp screen.
        icon.addPixmap(QPixmap(QStringLiteral(":/icons/%1x%1/apps/hobelcam.png").arg(size)));
    return icon;
}

} // namespace hobel::shell
