#pragma once

/**
 * @file
 * @brief Shape `CText` runs into positioned glyphs for the PDF writer, with no GL involved.
 * @details Mirrors the rigVarFont draw path so paper matches screen; font names resolve under
 * `data/fonts/` the same way.
 */

#include <string>
#include <vector>

#include "CText.h"

namespace VarFont {
struct Face;
struct PlacedGlyph;
} // namespace VarFont

namespace rigkit {
namespace pdf {

/**
 * @brief Sync `CText` POD onto an ImVarFont Face (axes / features / kerning).
 * @details Same rules as rigVarFont `STextDraw` - no GL. HarfBuzz is used when
 * the Face was built with it and kerning/features ask for shaping.
 */
void syncFaceFromText(VarFont::Face* face, const ecs::CText& text);

/**
 * @brief Resolve a font path the same way as rigVarFont (`data/fonts/` + `.ttf`).
 */
std::string resolveFontPath(const std::string& fontPath);

/**
 * @brief Shape UTF-8 with ImVarFont `LayoutGlyphs` (HB when available).
 * @return false when face/text invalid.
 */
bool layoutText(VarFont::Face* face, const ecs::CText& text, float emPx,
				std::vector<VarFont::PlacedGlyph>& out);

} // namespace pdf
} // namespace rigkit
