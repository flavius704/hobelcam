// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"
#include "proto/frame.h"

#include <QByteArray>
#include <QByteArrayView>
#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// Both ends of docs/protocol.md, "View stream": the host turns two versions of the project
// into an update, and a window makes from the updates the read-only copy that it draws.
namespace hobel::proto {

struct ViewLimits {
    qint64 bytes = qint64(256) << 20; // of all chunks
    qint64 chunks = 512;
    qint64 chunk = kLargestChunk;
    qint64 begin = kLargestMessage;
};

struct ProjectRevision {
    std::int64_t number = 0;
    doc::ProjectPtr project;
};

// ---- The host's end

// What one revision changed, ready to send: begin(), then every nextChunk() in a frame of
// kind View, then end(). It shares the project and makes the chunks one by one, so that a
// slow window costs the host little memory.
class ViewUpdate {
public:
    // `before` is what the window has, or null for everything. Objects that did not change
    // are found by their pointers. Everything is sent if the difference is over a limit;
    // nothing is returned if that is over a limit too.
    static std::optional<ViewUpdate> between(const ProjectRevision* before,
                                             const ProjectRevision& after,
                                             const ViewLimits& limits = {});

    bool isFull() const { return m_full; }
    qint64 chunks() const { return m_chunks; }
    // Payloads of kind Message.
    const QByteArray& begin() const { return m_begin; }
    QByteArray end() const;
    // Nothing after the last one.
    std::optional<QByteArray> nextChunk();

private:
    struct Record {
        const doc::Object* object;
        const doc::Layer* layer;
        std::uint32_t order;
    };

    ViewUpdate(ProjectRevision after, qint64 chunkSize)
        : m_after(std::move(after)), m_chunkSize(chunkSize) {}
    static std::optional<ViewUpdate> make(const ProjectRevision* before,
                                          const ProjectRevision& after, const ViewLimits& limits);
    bool appendPiece(QByteArray& out);

    ProjectRevision m_after; // keeps alive what the records point to
    qint64 m_chunkSize;
    bool m_full = true;
    qint64 m_chunks = 0;
    QByteArray m_begin;
    std::vector<Record> m_records;

    // Where nextChunk() is.
    qint64 m_sent = 0; // chunks
    std::size_t m_record = 0;
    std::vector<const geom::Contour*> m_contours; // of that record, once it is begun
    bool m_begun = false;
    std::size_t m_contour = 0;
    std::size_t m_segment = 0; // 0 also before the head of the contour
    bool m_inContour = false;
    QByteArray m_rest; // did not fit into the last chunk
};

// ---- The window's end

// A top-level object as it is drawn: the contours of a group and all in it are one list.
struct Drawable {
    doc::Id id;
    std::vector<geom::Contour> contours;
};
using DrawablePtr = std::shared_ptr<const Drawable>;

struct ViewLayer {
    doc::Id id;
    QString name;
    doc::Colour colour;
    bool visible = true;
    bool locked = false;
    std::vector<DrawablePtr> drawables; // back to front
};

struct ViewSheet {
    doc::Id id;
    QString name;
    doc::Size size;
    doc::Id activeLayer;
    std::vector<ViewLayer> layers; // bottom to top
};

// A view never changes: an update makes a new one, which shares the drawables that stayed.
struct View {
    std::int64_t revision = 0;
    std::vector<ViewSheet> sheets;
};
using ViewPtr = std::shared_ptr<const View>;

// Puts views together from what the host sends. Nothing of an update shows before all of it
// has arrived and was found to be sound.
class ViewReader {
public:
    enum class Step {
        Reading,  // more is to come
        Applied,  // view() is new
        Gap,      // an update to a view that is not here: subscribe again, then restart()
        Malformed // problem() says why. Close the connection
    };

    explicit ViewReader(const ViewLimits& limits = {}) : m_limits(limits) {}

    Step begin(const QJsonObject& params); // of view.begin
    Step chunk(QByteArrayView payload);
    Step end(const QJsonObject& params); // of view.end

    // The reply to view.subscribe has come, so what follows belongs to the new stream.
    // Before it, what still comes of the old one is ignored after a gap.
    void restart();

    // Null before the first one.
    const ViewPtr& view() const { return m_view; }
    const QString& problem() const { return m_problem; }

private:
    Step malformed(const QString& problem);
    std::optional<ViewPtr> apply();

    ViewLimits m_limits;
    ViewPtr m_view;
    QString m_problem;
    bool m_gap = false;

    // The update that is being read.
    bool m_reading = false;
    std::shared_ptr<View> m_next; // sheets and layers, still without drawables
    bool m_full = false;
    std::vector<doc::Id> m_remove;
    qint64 m_chunks = 0;
    qint64 m_arrived = 0;
    QByteArray m_records;
};

} // namespace hobel::proto
