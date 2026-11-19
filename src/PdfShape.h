#pragma once

/**
 * @file
 * @brief Shape `CText` runs into positioned glyphs for the PDF writer, with no GL involved.
 * @details Mirrors the rigVarFont draw path so paper matches screen; font names resolve under
 * `data/fonts/` the same way. When axes / tracking / features leave the default face, glyph
 * outlines are taken from the FreeType instance so PDF paint matches the screen morph.
 */

#include <cstdint>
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
 * @details Same rules as rigVarFont `STextDraw` - no GL. Always calls `ApplyAxes` so
 * FreeType outlines match the POD instance (PDF has no GPU morph path).
 */
void syncFaceFromText(VarFont::Face* face, const ecs::CText& text);

/**
 * @brief Resolve a font path (packet root, then host `data/fonts/` + `.ttf`).
 * @details Matches `layout::resolveFontFilePath` search order.
 */
std::string resolveFontPath(const std::string& fontPath, const std::string& packetRoot = {});

/**
 * @brief Shape UTF-8 with ImVarFont `LayoutGlyphs` (HB when available).
 * @return false when face/text invalid.
 */
bool layoutText(VarFont::Face* face, const ecs::CText& text, float emPx,
				std::vector<VarFont::PlacedGlyph>& out);

/**
 * @brief True when PDF must emit FreeType outlines instead of embedding the default TTF.
 * @details Axes off default, tracking, or OpenType features change glyph shape or advance
 * relative to a plain `Tj` of the file on disk.
 */
bool needsOutlineEmit(VarFont::Face* face, const ecs::CText& text);

/** @brief One contour command in font design units (Y up, origin at the glyph origin). */
struct GlyphPathCmd {
	enum class Type { Move, Line, Cubic, Close };
	Type type = Type::Move;
	float x = 0.f;
	float y = 0.f;
	float x1 = 0.f;
	float y1 = 0.f;
	float x2 = 0.f;
	float y2 = 0.f;
};

/**
 * @brief Decompose glyph @p glyphIndex from the current FreeType instance into design-unit paths.
 * @details Face axes must already be applied (`syncFaceFromText` / `layoutText`).
 */
bool glyphOutline(VarFont::Face* face, std::uint32_t glyphIndex, std::vector<GlyphPathCmd>& out);

/** @brief Font units per em for scaling design-unit outlines into page units. */
float faceUnitsPerEm(VarFont::Face* face);

/** @brief Ascender in the same units as @p emPx (LayoutGlyphs baseline offset). */
float faceAscenderPx(VarFont::Face* face, float emPx);

} // namespace pdf
} // namespace rigkit
