// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QString>

#ifdef Q_OS_UNIX
#include <filesystem>
#include <system_error>

namespace hobel::test {

inline constexpr const char* kOnlyText = "The disk takes only names that are UTF-8";

// Whether a name in the folder can be any bytes. The disks of macOS take only text.
inline bool takesAnyBytes(const QString& folder) {
    const auto trial = std::filesystem::path(folder.toStdString()) / "trial\377";
    std::error_code failed;
    if (!std::filesystem::create_directory(trial, failed))
        return false;
    std::filesystem::remove(trial, failed);
    return true;
}

} // namespace hobel::test
#endif
