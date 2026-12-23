// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "doc/document.h"

#include <QHash>

#include <cstdint>

// Which connection last changed which item, so that an edit can be refused only if somebody
// else changed what it depends on (docs/protocol.md, "Preconditions for edits").
namespace hobel::doc {

// A connection to the host. A client that connects again gets another number.
using ClientId = std::int64_t;

class ItemChanges {
public:
    // What `client` changed with the commit that made `revision`. Revisions only grow.
    // `delta` is difference(before, after).
    void record(std::int64_t revision, ClientId client, const Project& before, const Project& after,
                const Delta& delta);

    // Whether a client other than this one changed the item after that revision.
    // For an object: created, changed or deleted, itself or anything inside it.
    // For a layer: created, deleted, or its name, colour, visible or locked.
    bool changedByOthers(const Id& id, std::int64_t since, ClientId client) const;
    // The same for the objects on a layer: added, removed, reordered or changed.
    bool contentsChangedByOthers(const Id& layer, std::int64_t since, ClientId client) const;

    void clear();

private:
    // Two revisions answer the question for every client: for the last one to change the
    // item the second counts, for all others the first.
    struct Last {
        std::int64_t revision = 0;
        ClientId client = 0;
        std::int64_t byAnother = -1; // the last by any client but that one; -1 for none
    };
    // Deleted items stay, since undo can bring them back.
    using Items = QHash<std::uint64_t, Last>; // by idKey()
    static void note(Items& items, std::uint64_t key, std::int64_t revision, ClientId client);
    static bool changed(const Items& items, const Id& id, std::int64_t since, ClientId client);

    Items m_items;    // objects and layers
    Items m_contents; // of layers
};

} // namespace hobel::doc
