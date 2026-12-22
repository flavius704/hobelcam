// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include <QByteArray>
#include <QByteArrayView>
#include <QString>

#include <cstdint>
#include <optional>

// The frames of docs/protocol.md, "Stream and handshake": a length, a kind and the payload.
namespace hobel::proto {

inline constexpr qint64 kLargestMessage = 8 * 1024 * 1024;
inline constexpr qint64 kLargestChunk = 1024 * 1024;

enum class FrameKind : std::uint8_t {
    Message = 1, // one JSON object
    View = 2     // a piece of a view, only from the host
};

struct Frame {
    FrameKind kind = FrameKind::Message;
    QByteArray payload;
};

// The bytes to send. Nothing if a payload of that size is not allowed.
std::optional<QByteArray> frameBytes(FrameKind kind, QByteArrayView payload);

// Puts frames together from the pieces in which they arrive.
class FrameReader {
public:
    enum class End { Host, Client };

    // `end` is the one that reads. Only a client gets views.
    explicit FrameReader(End end) : m_end(end) {}

    // Takes bytes from the front of `bytes` up to the end of one frame, and gives the frame.
    // Nothing if it needs more bytes. Call it until `bytes` is empty. After an error it takes
    // everything and gives nothing.
    std::optional<Frame> read(QByteArrayView& bytes);

    // What was wrong, for the log. The stream has no place to go on from, so the connection
    // has to be closed. Empty if all is well.
    const QString& problem() const { return m_problem; }

    // True in the middle of a frame. The peer must not close the connection then, and must
    // not stay silent for long.
    bool isPartial() const { return !m_header.isEmpty(); }

private:
    End m_end;
    QByteArray m_header;
    QByteArray m_payload;
    qsizetype m_size = 0;
    QString m_problem;
};

} // namespace hobel::proto
