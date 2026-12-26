#pragma once

/**
 * @file
 * @brief Write page, path, text, and image POD out as a PDF file.
 * @details Output only - nothing here parses or rasterizes PDF.
 */

#include <string>
#include <vector>

namespace rigkit {

class MEcs;

namespace pdf {

/**
 * @brief Print / PDF/X options for one export.
 * @details Empty `pdfX` leaves the project envelope unchanged. `spreads` writes one
 * sheet per document spread (`layout::documentSpreads`: facing start side, keepWithNext
 * chains, and 3+ leaf cover wraps such as back|spine|front laid flat). A document with
 * facing off falls back to a lone first leaf, then verso|recto pairs. Per-page
 * (POD) emit also paints spanning items from other leaves of the same facing
 * spread onto each sheet, clipped to that page's bleed. Marks live in slug;
 * slug is expanded when marks are on and the page has no room.
 */
struct PdfExportOptions {
	bool spreads = false;
	bool cropMarks = false;
	bool bleedMarks = false;
	bool registrationMarks = false;
	bool colorBars = false;
	bool pageInfo = true;
	/// Include the document's slug area and slug items even when no printer marks are enabled.
	bool includeSlug = false;
	/// Gap from the outer bleed edge to the start of crop, bleed, and fold marks.
	float markOffsetPt = 6.f;
	float markLengthPt = 18.f;
	std::string pdfX;
	std::string outputCondition;
	std::string outputProfile;
	/// Well-known RGB token for untagged raster (document policy). Absent/empty = srgb.
	std::string untaggedRgbProfile;
	/// Host path to the ICC for `untaggedRgbProfile` (resolved by the host).
	std::string untaggedRgbProfilePath;
	/// ICC intent kebab literal; empty = relative-colorimetric.
	std::string renderingIntent;
	std::string markFontPath;
	/// When false, page content stays uncompressed (pack smokes that scan operators).
	bool compressStreams = true;
	/// When true, missing fonts fail the write and no file is left behind.
	bool strictFonts = false;
	/// Print every spot ink as its CMYK equivalent for this export (on top of the document's
	/// Ink Manager rules). The document and its swatches stay unchanged.
	bool convertSpotsToProcess = false;
	/// Host-authored layer tags to omit (e.g. POD/Press: guide, proof).
	std::vector<std::string> omitLayerTags;
};

/** @brief One export defect (missing font, writer error, …). */
struct PdfWriteProblem {
	std::string code;
	std::string message;
	std::string entity;
	int pageIndex = -1;
};

/** @brief Outcome of `writeFile` — ok plus any problems found. */
struct PdfWriteResult {
	bool ok = false;
	std::vector<PdfWriteProblem> problems;
};

/**
 * @brief Emit a PDF from page / path / text POD already on @p ecs.
 * @details One file, pages sorted by `CPage::index`. Content is parented to a
 * page via `CRelationship`. Coordinates use the page `unit` and `originAnchor`.
 * `CAssetRef` (Kind::Image) + `CRectangle` on the same entity is drawn into the
 * frame (JPEG / PNG / TIFF via PDF-Writer).
 * @return `ok` false on empty path, missing pages, writer failure, or (when
 * `strictFonts`) missing fonts. Problems always list missing fonts when found.
 */
PdfWriteResult writeFile(MEcs& ecs, const std::string& path, const PdfExportOptions& opts = {});

} // namespace pdf
} // namespace rigkit
