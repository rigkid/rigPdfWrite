#pragma once

/**
 * @file
 * @brief Write page, path, and text POD out as a PDF file.
 * @details Output only - nothing here parses or rasterizes PDF.
 */

#include <string>

namespace rigkit {

class MEcs;

namespace pdf {

/**
 * @brief Emit a PDF from page / path / text POD already on @p ecs.
 * @details One file, pages sorted by `CPage::index`. Content is parented to a
 * page via `CRelationship`. Coordinates use the page `unit` and `originAnchor`.
 * @return false on empty path, missing pages, or writer failure.
 */
bool writeFile(MEcs& ecs, const std::string& path);

} // namespace pdf
} // namespace rigkit
