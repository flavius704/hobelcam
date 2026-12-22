// SPDX-License-Identifier: EUPL-1.2
#include "proto/frame.h"

#include <QtEndian>

#include <algorithm>

namespace hobel::proto {

namespace {

constexpr qsizetype kHeader = 5;

// 0 for a kind that does not exist.
qint64 largest(std::uint8_t kind) {
    switch (kind) {
    case std::uint8_t(FrameKind::Message):
        return kLargestMessage;
    case std::uint8_t(FrameKind::View):
        return kLargestChunk;
    default:
        return 0;
    }
}

void moveBytes(QByteArrayView& from, QByteArray& to, qsizetype wanted) {
    const qsizetype count = std::min(from.size(), wanted - to.size());
    to.append(from.first(count));
    from = from.sliced(count);
}

} // namespace

std::optional<QByteArray> frameBytes(FrameKind kind, QByteArrayView payload) {
    if (payload.isEmpty() || payload.size() > largest(std::uint8_t(kind)))
        return std::nullopt;
    QByteArray bytes;
    bytes.reserve(kHeader + payload.size());
    bytes.resize(4);
    qToLittleEndian(quint32(payload.size()), bytes.data());
    bytes.append(char(kind));
    bytes.append(payload);
    return bytes;
}

std::optional<Frame> FrameReader::read(QByteArrayView& bytes) {
    if (!m_problem.isEmpty()) {
        bytes = {};
        return std::nullopt;
    }
    if (m_header.size() < kHeader) {
        moveBytes(bytes, m_header, kHeader);
        if (m_header.size() < kHeader)
            return std::nullopt;
        const auto kind = std::uint8_t(m_header[4]);
        const quint32 size = qFromLittleEndian<quint32>(m_header.constData());
        if (largest(kind) == 0)
            m_problem = QStringLiteral("A frame has the unknown kind %1.").arg(kind);
        else if (kind == std::uint8_t(FrameKind::View) && m_end == End::Host)
            m_problem = QStringLiteral("A client sent a view.");
        else if (size == 0 || size > largest(kind))
            m_problem = QStringLiteral("A frame of kind %1 has %2 bytes. It can have 1 to %3.")
                            .arg(QString::number(kind), QString::number(size),
                                 QString::number(largest(kind)));
        if (!m_problem.isEmpty()) {
            bytes = {};
            return std::nullopt;
        }
        m_size = qsizetype(size);
    }
    // Grows with what arrives, not with what the header promised.
    moveBytes(bytes, m_payload, m_size);
    if (m_payload.size() < m_size)
        return std::nullopt;
    Frame frame{FrameKind(std::uint8_t(m_header[4])), std::move(m_payload)};
    m_header.clear();
    m_payload = {};
    return frame;
}

} // namespace hobel::proto
