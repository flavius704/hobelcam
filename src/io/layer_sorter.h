// SPDX-License-Identifier: EUPL-1.2
#pragma once

#include "io/import_builder.h"
#include "io/pdf_content.h"
#include "io/pdf_groups.h"

#include <QHash>
#include <QString>

#include <cstddef>
#include <optional>
#include <utility>
#include <vector>

namespace hobel::io {

// Puts painted paths on layers: those of the file, with an unnamed one at the bottom for what is
// on none, or one for each colour. See readPdf().
class LayerSorter {
public:
    // `fromPostScript` as in PdfOptions.
    LayerSorter(ImportBuilder& builder, bool byColour, bool fromPostScript = false);

    // On top of those before. The first one is group 0 of the paths.
    void addLayer(const pdf::Group& layer);
    // False if a limit stopped it.
    bool add(pdf::PaintedPath&& path);
    bool hasUsedLayers() const { return m_hasUsedLayers; }

private:
    std::size_t layerFor(const pdf::PaintedPath& path, const pdf::Paint& paint);

    ImportBuilder& m_builder;
    bool m_byColour;
    bool m_fromPostScript;
    bool m_hasUsedLayers = false;
    std::vector<pdf::Group> m_fileLayers;
    std::vector<char> m_hasColour; // for each layer of the result
    QHash<std::pair<qint64, QString>, std::size_t> m_byName;
};

} // namespace hobel::io
