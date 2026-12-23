// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArrayView>
#include <QString>

#include <optional>

namespace hobel::io {

// Text of the 8-bit code pages that older drawings use: 1250 to 1258, 874, 437, 850, 852 and
// 866, and 932, 936, 949 and 950 where Qt has them. Nothing for any other page.
std::optional<QString> decodedFromPage(QByteArrayView text, int page);

} // namespace hobel::io
