// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QDir>
#include <QString>

namespace hobel::proto {

// The folder that a test has put in place of one of the user's, or an empty text. On Linux Qt looks
// at such variables itself, for everybody. Elsewhere only a test may use them: there people set
// them for their terminal alone, and a window started from the desktop would not see them. Then a
// command and the window would keep their records and recovery data in different folders, without
// a word, and each would open the project for itself.
inline QString folderOfTest([[maybe_unused]] const char* variable) {
#ifdef Q_OS_LINUX
    return {};
#else
    if (!qEnvironmentVariableIsSet("HOBEL_TEST_FOLDERS"))
        return {};
    const QString folder = QDir::fromNativeSeparators(qEnvironmentVariable(variable));
    return QDir::isAbsolutePath(folder) ? folder : QString();
#endif
}

} // namespace hobel::proto
